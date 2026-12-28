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

static void *serve(void *arg);
static void read_sni(int socket, char *sni, size_t size);
static void parse_sni(const unsigned char *hello, size_t length, char *sni, size_t size);
static int listen_loopback(uint16_t *port);
static int connect_loopback(uint16_t port);
static SSL_CTX *server_context(const char *certs, const char *name);
static void run(SSL_CTX *client, SSL_CTX *served, const struct connection *c);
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
			run(client, signed_server, &c[i]);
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
			run(client, self_server, &c[i]);
	}

	/* The refused arguments, and a judgement before any handshake. */
	refusals(client);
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

/* Makes one connection with the client's settings and checks the judgement. */
static void
run(
	SSL_CTX *client,
	SSL_CTX *served,
	const struct connection *c)
{
	struct server server;
	enum rdp_tls_trust trust;
	char fingerprint[65];
	uint16_t port;
	SSL *ssl;
	int socket;
	int connected;
	int error;

	/* The server waits for one connection. */
	memset(&server, 0, sizeof(server));
	server.context = served;
	server.listener = listen_loopback(&port);
	if (pthread_create(&server.thread, NULL, serve, &server) != 0)
		exit(1);

	/* The client connects and judges. */
	socket = connect_loopback(port);
	ssl = rdp_tls_new(client, c->host);
	trust = RDP_TLS_TRUST_CA;
	fingerprint[0] = 'x';
	connected = 0;
	error = -1;
	if (ssl != NULL && SSL_set_fd(ssl, socket) == 1 && SSL_connect(ssl) == 1) {
		connected = 1;
		error = rdp_tls_judge(ssl, c->pin, &trust, fingerprint, sizeof(fingerprint));
	}
	SSL_free(ssl);
	close(socket);
	(void)pthread_join(server.thread, NULL);
	close(server.listener);

	/* Compares with what is expected. */
	if (connected == 0 || server.failed != 0 || error != 0 || trust != c->trust ||
	    strcmp(fingerprint, c->fingerprint) != 0 || strcmp(server.sni, c->sni) != 0) {
		fprintf(stderr, "rdp-tls: host '%s' pin %.8s: connected %d error %d trust %d (want %d) fp %.8s sni '%s' (want '%s')\n",
			c->host, c->pin == NULL ? "(null)" : c->pin, connected, error, (int)trust,
			(int)c->trust, fingerprint, server.sni, c->sni);
		failures++;
	}
}

/* Refused hosts and arguments, and a judgement before the handshake. */
static void
refusals(
	SSL_CTX *client)
{
	char long_host[257];
	enum rdp_tls_trust trust;
	char fingerprint[65];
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
	SSL_free(ssl);
}
