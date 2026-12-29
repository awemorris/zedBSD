/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the RDP client's TLS against a server on 127.0.0.1: the four
 * judgements, the fingerprint, what is sent as SNI, and hosts that no
 * certificate can name.  Run by rdp-tls-host-test.sh, which makes the
 * certificates:
 *
 *   rdp-tls-host-test CERTDIR LEAF_FINGERPRINT SELF_FINGERPRINT
 */

#include "userland/desktop/librdp/rdp-internal.h"
#include "userland/desktop/librdp/rdp-tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <crypto/err.h>
#include <crypto/x509.h>
#include <ssl/ssl.h>

/* A fingerprint that neither certificate has. */
#define OTHER_FP	"0000000000000000000000000000000000000000000000000000000000000000"

/* One server: its certificate, its listening socket, and the name it saw in the ClientHello. */
struct server {
	SSL_CTX *context;
	int listener;
	pthread_t thread;
	char sni[256];
	int failed;
};

/* One connection to make and what is expected of it. */
struct connection {
	const char *host;
	const char *pin;
	enum rdp_tls_trust trust;
	const char *fingerprint;
	const char *sni;
};

/* How many checks have failed. */
static unsigned failures;

/* One DER-encoded test certificate loaded from disk. */
struct der_blob {
	uint8_t *data;
	size_t len;
};

static void *serve(void *arg);
static void read_sni(int socket, char *sni, size_t size);
static void parse_sni(const unsigned char *hello, size_t length, char *sni, size_t size);
static int listen_loopback(uint16_t *port);
static int connect_loopback(uint16_t port);
static SSL_CTX *server_context(const char *certs, const char *name);
static int load_der_file(const char *certs, const char *name, struct der_blob *out);
static void test_i2d_x509(const struct der_blob *der);
static void run(SSL_CTX *client, SSL_CTX *served, const struct connection *c, const struct der_blob *want_der);
static void refusals(SSL_CTX *client);

/*
 * Runs every connection against the certificates of the directory.
 */
int
main(
	int argc,
	char **argv)
{
	char path[1024];
	SSL_CTX *signed_server;
	SSL_CTX *self_server;
	SSL_CTX *client;
	struct der_blob leaf_der;
	struct der_blob self_der;
	const char *leaf;
	const char *self;
	int result;

	/* The certificates and their fingerprints. */
	if (argc != 4) {
		fprintf(stderr, "usage: %s CERTDIR LEAF_FINGERPRINT SELF_FINGERPRINT\n", argv[0]);
		return 2;
	}
	leaf = argv[2];
	self = argv[3];
	signal(SIGPIPE, SIG_IGN);

	/* Loads the expected DER encodings of the leaf and self-signed certificates. */
	if (load_der_file(argv[1], "leaf", &leaf_der) != 0 ||
	    load_der_file(argv[1], "self", &self_der) != 0) {
		printf("rdp-tls: FAIL (DER load)\n");
		return 1;
	}
	test_i2d_x509(&leaf_der);

	/* The two servers and the client, which trusts the test CA besides the system's roots. */
	signed_server = server_context(argv[1], "leaf");
	self_server = server_context(argv[1], "self");
	client = rdp_tls_context_new();
	if (signed_server == NULL || self_server == NULL || client == NULL) {
		printf("rdp-tls: FAIL (setup)\n");
		return 1;
	}
	(void)snprintf(path, sizeof(path), "%s/ca.pem", argv[1]);
	result = SSL_CTX_load_verify_locations(client, path, NULL);
	if (result != 1) {
		printf("rdp-tls: FAIL (CA)\n");
		return 1;
	}

	/* A CA-signed certificate with a matching name or address is trusted, whatever is remembered. */
	{
		const struct connection c[] = {
			{ "localhost", NULL, RDP_TLS_TRUST_CA, leaf, "localhost" },
			{ "localhost", OTHER_FP, RDP_TLS_TRUST_CA, leaf, "localhost" },
			{ "127.0.0.1", NULL, RDP_TLS_TRUST_CA, leaf, "" },
			{ "::1", NULL, RDP_TLS_TRUST_CA, leaf, "" },
			{ "::1%2", "", RDP_TLS_TRUST_CA, leaf, "" },

			/* Another name is not verified, with and without a pin. */
			{ "other.test", NULL, RDP_TLS_TRUST_UNKNOWN, leaf, "other.test" },
			{ "other.test", leaf, RDP_TLS_TRUST_PIN, leaf, "other.test" },
			{ "127.0.0.2", NULL, RDP_TLS_TRUST_UNKNOWN, leaf, "" },
			{ "my_pc", NULL, RDP_TLS_TRUST_UNKNOWN, leaf, "my_pc" },

			/* Hosts no certificate can name never verify, but still take a pin. */
			{ "my~pc", NULL, RDP_TLS_TRUST_UNKNOWN, leaf, "" },
			{ "my~pc", leaf, RDP_TLS_TRUST_PIN, leaf, "" },
			{ "localhost..", NULL, RDP_TLS_TRUST_UNKNOWN, leaf, "" },
			{ "%:", NULL, RDP_TLS_TRUST_UNKNOWN, leaf, "" },
			{ "%localhost", NULL, RDP_TLS_TRUST_UNKNOWN, leaf, "" },
			{ "1:2", NULL, RDP_TLS_TRUST_UNKNOWN, leaf, "" }
		};
		size_t i;

		for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
			run(client, signed_server, &c[i], &leaf_der);
	}

	/* A self-signed certificate is judged by the remembered fingerprint. */
	{
		const struct connection c[] = {
			{ "localhost", NULL, RDP_TLS_TRUST_UNKNOWN, self, "localhost" },
			{ "localhost", "", RDP_TLS_TRUST_UNKNOWN, self, "localhost" },
			{ "localhost", self, RDP_TLS_TRUST_PIN, self, "localhost" },
			{ "localhost", leaf, RDP_TLS_TRUST_CHANGED, self, "localhost" },
			{ "127.0.0.1", OTHER_FP, RDP_TLS_TRUST_CHANGED, self, "" }
		};
		size_t i;

		for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
			run(client, self_server, &c[i], &self_der);
	}

	/* The refused arguments, and a judgement before any handshake. */
	refusals(client);
	free(leaf_der.data);
	free(self_der.data);
	SSL_CTX_free(client);
	SSL_CTX_free(signed_server);
	SSL_CTX_free(self_server);

	/* The count of failures names the result. */
	if (failures != 0U) {
		printf("rdp-tls: FAIL (%u)\n", failures);
		return 1;
	}
	return 0;
}

/* Accepts one connection, notes the SNI of its ClientHello, and runs the handshake. */
static void *
serve(
	void *arg)
{
	struct server *server;
	SSL *ssl;
	char byte;
	int socket;

	server = (struct server *)arg;
	socket = accept(server->listener, NULL, NULL);
	if (socket < 0) {
		server->failed = 1;
		return NULL;
	}
	read_sni(socket, server->sni, sizeof(server->sni));
	ssl = SSL_new(server->context);
	if (ssl == NULL || SSL_set_fd(ssl, socket) != 1 || SSL_accept(ssl) != 1) {
		server->failed = 1;
	} else {
		/* Waits for the client to close. */
		(void)SSL_read(ssl, &byte, 1);
	}
	SSL_free(ssl);
	close(socket);
	return NULL;
}

/* Reads the first record without taking it, and finds the server name in it. */
static void
read_sni(
	int socket,
	char *sni,
	size_t size)
{
	static const struct timespec pause = { 0, 1000000L };
	unsigned char bytes[4096];
	size_t need;
	ssize_t got;
	unsigned tries;

	sni[0] = '\0';
	need = 5;
	for (tries = 0; tries < 5000; tries++) {
		got = recv(socket, bytes, sizeof(bytes), MSG_PEEK);
		if (got <= 0)
			return;
		if ((size_t)got >= 5)
			need = 5 + (size_t)((bytes[3] << 8) | bytes[4]);
		if ((size_t)got >= need && (size_t)got >= 5) {
			parse_sni(bytes + 5, need - 5, sni, size);
			return;
		}
		(void)nanosleep(&pause, NULL);
	}
}

/* Finds the server_name extension of a ClientHello (RFC 6066 3). */
static void
parse_sni(
	const unsigned char *hello,
	size_t length,
	char *sni,
	size_t size)
{
	size_t at;
	size_t end;
	size_t n;
	unsigned type;

	/* The handshake header, the version and the random. */
	at = 4 + 2 + 32;
	if (at >= length || hello[0] != 1)
		return;
	at += 1 + (size_t)hello[at];
	if (at + 2 > length)
		return;
	at += 2 + (size_t)((hello[at] << 8) | hello[at + 1]);
	if (at >= length)
		return;
	at += 1 + (size_t)hello[at];
	if (at + 2 > length)
		return;
	end = at + 2 + (size_t)((hello[at] << 8) | hello[at + 1]);
	at += 2;
	if (end > length)
		return;

	/* Each extension in turn. */
	while (at + 4 <= end) {
		type = (unsigned)((hello[at] << 8) | hello[at + 1]);
		n = (size_t)((hello[at + 2] << 8) | hello[at + 3]);
		at += 4;
		if (at + n > end)
			return;
		if (type == 0 && n >= 5) {
			n = (size_t)((hello[at + 3] << 8) | hello[at + 4]);
			if (n < size && at + 5 + n <= end) {
				memcpy(sni, hello + at + 5, n);
				sni[n] = '\0';
			}
			return;
		}
		at += n;
	}
}

/* Listens on a free port of 127.0.0.1. */
static int
listen_loopback(
	uint16_t *port)
{
	struct sockaddr_in address;
	socklen_t length;
	int listener;

	listener = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof(address);
	if (listener < 0 || bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
	    listen(listener, 1) != 0 ||
	    getsockname(listener, (struct sockaddr *)&address, &length) != 0) {
		perror("rdp-tls: listen");
		exit(1);
	}
	*port = ntohs(address.sin_port);
	return listener;
}

/* Connects to the port of 127.0.0.1. */
static int
connect_loopback(
	uint16_t port)
{
	struct sockaddr_in address;
	int client;

	client = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons(port);
	if (client < 0 || connect(client, (struct sockaddr *)&address, sizeof(address)) != 0) {
		perror("rdp-tls: connect");
		exit(1);
	}
	return client;
}

/* A server's context with NAME.pem and NAME.key. */
static SSL_CTX *
server_context(
	const char *certs,
	const char *name)
{
	char cert[1024];
	char key[1024];
	SSL_CTX *context;

	(void)snprintf(cert, sizeof(cert), "%s/%s.pem", certs, name);
	(void)snprintf(key, sizeof(key), "%s/%s.key", certs, name);
	context = SSL_CTX_new(TLS_server_method());
	if (context == NULL ||
	    SSL_CTX_use_certificate_file(context, cert, SSL_FILETYPE_PEM) != 1 ||
	    SSL_CTX_use_PrivateKey_file(context, key, SSL_FILETYPE_PEM) != 1) {
		fprintf(stderr, "rdp-tls: cannot load %s\n", name);
		return NULL;
	}
	return context;
}

/* Loads NAME.der from certs into out. */
static int
load_der_file(
	const char *certs,
	const char *name,
	struct der_blob *out)
{
	char path[1024];
	FILE *fp;
	long size;
	size_t got;

	out->data = NULL;
	out->len = 0U;
	(void)snprintf(path, sizeof(path), "%s/%s.der", certs, name);
	fp = fopen(path, "rb");
	if (fp == NULL)
		return -1;
	if (fseek(fp, 0L, SEEK_END) != 0) {
		fclose(fp);
		return -1;
	}
	size = ftell(fp);
	if (size <= 0L || fseek(fp, 0L, SEEK_SET) != 0) {
		fclose(fp);
		return -1;
	}
	out->data = (uint8_t *)malloc((size_t)size);
	if (out->data == NULL) {
		fclose(fp);
		return -1;
	}
	got = fread(out->data, 1U, (size_t)size, fp);
	fclose(fp);
	if (got != (size_t)size) {
		free(out->data);
		out->data = NULL;
		return -1;
	}
	out->len = got;
	return 0;
}

/* Exercises all calling conventions of i2d_X509 against a known DER certificate. */
static void
test_i2d_x509(
	const struct der_blob *der)
{
	const unsigned char *in;
	unsigned char *alloc_buf;
	unsigned char *fixed_buf;
	unsigned char *cursor;
	X509 *cert;
	int len;

	/* Null certificate must fail with -1 and leave an error queued. */
	ERR_clear_error();
	if (i2d_X509(NULL, NULL) != -1 || ERR_get_error() == 0UL) {
		fprintf(stderr, "rdp-tls: i2d_X509(NULL, NULL) did not fail cleanly\n");
		failures++;
	}

	/* Parses the DER via d2i_X509. */
	in = der->data;
	cert = d2i_X509(NULL, &in, (long)der->len);
	if (cert == NULL) {
		fprintf(stderr, "rdp-tls: d2i_X509 failed on test certificate\n");
		failures++;
		return;
	}

	/* Length query mode (out == NULL). */
	len = i2d_X509(cert, NULL);
	if (len != (int)der->len) {
		fprintf(stderr, "rdp-tls: i2d_X509 length mismatch (%d != %zu)\n", len, der->len);
		failures++;
	}

	/* Auto-allocating mode (*out == NULL): pointer stays at start of allocation. */
	alloc_buf = NULL;
	len = i2d_X509(cert, &alloc_buf);
	if (len != (int)der->len || alloc_buf == NULL || memcmp(alloc_buf, der->data, der->len) != 0) {
		fprintf(stderr, "rdp-tls: i2d_X509 auto-allocate mismatch\n");
		failures++;
	}
	free(alloc_buf);

	/* Caller-provided buffer mode (*out != NULL): pointer advances past DER. */
	fixed_buf = (unsigned char *)malloc(der->len + 1U);
	if (fixed_buf != NULL) {
		cursor = fixed_buf;
		len = i2d_X509(cert, &cursor);
		if (len != (int)der->len || cursor != fixed_buf + der->len ||
		    memcmp(fixed_buf, der->data, der->len) != 0) {
			fprintf(stderr, "rdp-tls: i2d_X509 caller-buffer mismatch\n");
			failures++;
		}
		free(fixed_buf);
	}
	X509_free(cert);
}

/* Makes one connection with the client's settings and checks the judgement and peer DER. */
static void
run(
	SSL_CTX *client,
	SSL_CTX *served,
	const struct connection *c,
	const struct der_blob *want_der)
{
	struct server server;
	enum rdp_tls_trust trust;
	char fingerprint[65];
	uint8_t *peer_der;
	size_t peer_der_len;
	const uint8_t *pubkey;
	size_t pubkey_len;
	uint16_t port;
	SSL *ssl;
	int socket;
	int connected;
	int error;
	int der_error;
	int pk_error;

	/* The server waits for one connection. */
	memset(&server, 0, sizeof(server));
	server.context = served;
	server.listener = listen_loopback(&port);
	if (pthread_create(&server.thread, NULL, serve, &server) != 0)
		exit(1);

	/* The client connects, judges, and extracts the peer certificate DER and public key. */
	socket = connect_loopback(port);
	ssl = rdp_tls_new(client, c->host);
	trust = RDP_TLS_TRUST_CA;
	fingerprint[0] = 'x';
	connected = 0;
	error = -1;
	der_error = -1;
	pk_error = -1;
	peer_der = NULL;
	peer_der_len = 0U;
	pubkey = NULL;
	pubkey_len = 0U;
	if (ssl != NULL && SSL_set_fd(ssl, socket) == 1 && SSL_connect(ssl) == 1) {
		connected = 1;
		error = rdp_tls_judge(ssl, c->pin, &trust, fingerprint, sizeof(fingerprint));
		der_error = rdp_tls_peer_certificate(ssl, &peer_der, &peer_der_len);
		if (der_error == 0)
			pk_error = rdp_credssp_extract_pubkey(peer_der, peer_der_len, &pubkey, &pubkey_len);
	}
	SSL_free(ssl);
	close(socket);
	(void)pthread_join(server.thread, NULL);
	close(server.listener);

	/* Compares judgement, DER bytes, and extracted P-256 public key with expectations. */
	if (connected == 0 || server.failed != 0 || error != 0 || trust != c->trust ||
	    strcmp(fingerprint, c->fingerprint) != 0 || strcmp(server.sni, c->sni) != 0 ||
	    der_error != 0 || peer_der == NULL || peer_der_len != want_der->len ||
	    memcmp(peer_der, want_der->data, want_der->len) != 0 ||
	    pk_error != RDP_OK || pubkey == NULL || pubkey_len != 65U || pubkey[0] != 0x04U) {
		fprintf(stderr, "rdp-tls: host '%s' pin %.8s: connected %d error %d trust %d (want %d) fp %.8s sni '%s' (want '%s') der_err %d der_len %zu pk_err %d pk_len %zu\n",
			c->host, c->pin == NULL ? "(null)" : c->pin, connected, error, (int)trust,
			(int)c->trust, fingerprint, server.sni, c->sni, der_error, peer_der_len, pk_error, pubkey_len);
		failures++;
	}
	free(peer_der);
}

/* Refused hosts and arguments, and a judgement before the handshake. */
static void
refusals(
	SSL_CTX *client)
{
	char long_host[257];
	enum rdp_tls_trust trust;
	char fingerprint[65];
	uint8_t *der;
	size_t der_len;
	SSL *ssl;

	/* No connection is made for an empty, missing or over-long host, or without a context. */
	memset(long_host, 'h', sizeof(long_host) - 1U);
	long_host[256] = '\0';
	if (rdp_tls_new(client, "") != NULL || rdp_tls_new(client, NULL) != NULL ||
	    rdp_tls_new(client, long_host) != NULL || rdp_tls_new(NULL, "h") != NULL) {
		fprintf(stderr, "rdp-tls: a refused host made a connection\n");
		failures++;
	}

	/* Before the handshake there is no certificate, so nothing is trusted. */
	ssl = rdp_tls_new(client, "localhost");
	trust = RDP_TLS_TRUST_CA;
	fingerprint[0] = 'x';
	if (ssl == NULL ||
	    rdp_tls_judge(ssl, NULL, &trust, fingerprint, sizeof(fingerprint)) != EPROTO ||
	    trust != RDP_TLS_TRUST_UNKNOWN || fingerprint[0] != '\0') {
		fprintf(stderr, "rdp-tls: a judgement before the handshake was not refused\n");
		failures++;
	}

	/* A missing place for the result, or a small one. */
	if (rdp_tls_judge(ssl, NULL, NULL, fingerprint, sizeof(fingerprint)) != EINVAL ||
	    rdp_tls_judge(ssl, NULL, &trust, fingerprint, 64U) != EINVAL ||
	    rdp_tls_judge(NULL, NULL, &trust, fingerprint, sizeof(fingerprint)) != EINVAL) {
		fprintf(stderr, "rdp-tls: a bad argument was taken\n");
		failures++;
	}

	/* Peer certificate retrieval before a handshake or with missing arguments is refused. */
	der = (uint8_t *)1;
	der_len = 99U;
	if (rdp_tls_peer_certificate(ssl, &der, &der_len) != EPROTO ||
	    der != NULL || der_len != 0U) {
		fprintf(stderr, "rdp-tls: peer cert before handshake was not refused\n");
		failures++;
	}
	if (rdp_tls_peer_certificate(NULL, &der, &der_len) != EINVAL ||
	    rdp_tls_peer_certificate(ssl, NULL, &der_len) != EINVAL ||
	    rdp_tls_peer_certificate(ssl, &der, NULL) != EINVAL) {
		fprintf(stderr, "rdp-tls: bad peer cert argument was taken\n");
		failures++;
	}
	SSL_free(ssl);
}
