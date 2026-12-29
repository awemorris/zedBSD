/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * RDP client worker thread: TCP connect via libkeiland, TLS handshake via
 * libssl, server certificate verification via rdp-tls, librdp state machine,
 * and H.264 decoding via rdp_decoder_ops.
 */

#include "rdp-thread.h"
#include "mikuterm.h"

#include "userland/desktop/librdp/rdp.h"

#include <crypto/crypto.h>
#include <ssl/ssl.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UNUSED_PARAMETER(x)	((void)(x))

/* Default TCP connect timeout in seconds when the caller passes 0. */
#define RDP_THREAD_DEFAULT_CONNECT_S	15U

/* Combined time limit for X.224 negotiation and the TLS handshake, in milliseconds. */
#ifndef RDP_THREAD_HANDSHAKE_TIMEOUT_MS
#define RDP_THREAD_HANDSHAKE_TIMEOUT_MS	15000U
#endif

/* Maximum time waited for one non-blocking send call, in milliseconds. */
#define RDP_THREAD_SEND_TIMEOUT_MS	5000

/* Negotiation failure codes from MS-RDPBCGR 2.2.1.2.2. */
#define RDP_FAILURE_SSL_NOT_ALLOWED	0x00000002U
#define RDP_FAILURE_NO_CERTIFICATE	0x00000003U
#define RDP_FAILURE_HYBRID_REQUIRED	0x00000005U

/*
 * Per-thread RDP session or certificate probe context.
 */
struct rdp_worker {
	struct rdp_tab *tab;
	struct rdp_host_entry target;
	const struct rdp_decoder_ops *decoder_ops;
	void *decoder_ctx;
	struct kl_socket *sock;
	struct kl_socket_waker *waker;
	SSL_CTX *ssl_ctx;
	SSL *ssl;
	int tls_active;
	struct rdp_client *client;
	uint32_t width;
	uint32_t height;
	uint32_t *frame_buf;
	size_t frame_cap;
	int verify;
	char pin[RDP_KNOWN_FINGERPRINT];
	int probe_only;
	int probe_done;
	int probe_error;
	enum rdp_tls_trust probe_trust;
	char probe_fingerprint[RDP_KNOWN_FINGERPRINT];
	uint64_t handshake_deadline_ms;
	int tab_ended;
	unsigned avc_log_count;
	int connected;
	int disconnected;
};

static void rdp_worker_main(void *arg);
static uint64_t worker_now_ms(void);
static int worker_remaining_ms(uint64_t deadline_ms, int fallback_ms, int *timeout_ms);
static int worker_feed_error(const struct rdp_client *client);
static int worker_connect_tcp(struct rdp_worker *w, unsigned timeout_sec);
static int worker_send_bytes(void *user, const uint8_t *data, size_t len);
static void worker_on_tls(void *user);
static void worker_on_connected(void *user, uint32_t width, uint32_t height);
static void worker_on_avc_frame(void *user, uint32_t frame_id, uint16_t codec_id, const struct rdp_avc_stream *avc);
static void worker_on_resize(void *user, uint32_t width, uint32_t height);
static void worker_on_disconnect(void *user, uint32_t error_info);
static void worker_drain_tab(struct rdp_worker *w);
static int worker_size_valid(uint32_t width, uint32_t height);

/*
 * Starts a detached worker thread for tab connecting to target.
 *
 * When verify is RDP_THREAD_VERIFY_PIN, the server certificate is checked
 * after the TLS handshake against system CAs and pin before any credentials
 * or RDP MCS messages are sent.  When verify is RDP_THREAD_VERIFY_NONE, the
 * certificate judgement is skipped (for one-time network display sessions).
 */
int
rdp_thread_start(
	struct rdp_tab *tab,
	const struct rdp_host_entry *target,
	const struct rdp_decoder_ops *decoder_ops,
	unsigned connect_timeout,
	int verify,
	const char *pin)
{
	struct rdp_thread_args *args;
	struct kl_thread_options opts;
	struct kl_thread *thr;
	int error;

	/* Refuses missing arguments, out-of-range dimensions, or an unknown verification mode. */
	if (tab == NULL || target == NULL || decoder_ops == NULL)
		return EINVAL;
	if (target->host_name[0] == '\0' || target->port == 0U)
		return EINVAL;
	if (target->width > RDP_MAX_DIMENSION || target->height > RDP_MAX_DIMENSION)
		return EINVAL;
	if (verify != RDP_THREAD_VERIFY_NONE && verify != RDP_THREAD_VERIFY_PIN)
		return EINVAL;

	/* Allocates the argument bundle owned by the detached thread. */
	args = (struct rdp_thread_args *)calloc(1U, sizeof(*args));
	if (args == NULL)
		return ENOMEM;

	/* Copies the session parameters and optional certificate pin. */
	args->tab = tab;
	args->target = *target;
	args->decoder_ops = decoder_ops;
	args->connect_timeout = connect_timeout > 0U ? connect_timeout : RDP_THREAD_DEFAULT_CONNECT_S;
	args->verify = verify;
	if (pin != NULL)
		(void)snprintf(args->pin, sizeof(args->pin), "%s", pin);

	/* Starts and detaches the worker thread. */
	memset(&opts, 0, sizeof(opts));
	opts.run = rdp_worker_main;
	opts.argument = args;
	opts.name = "rdp-client";
	opts.priority = KL_THREAD_PRIORITY_NORMAL;
	error = kl_thread_start(&opts, &thr);
	if (error != 0) {
		OPENSSL_cleanse(args->target.password, sizeof(args->target.password));
		free(args);
		return error;
	}
	(void)kl_thread_detach(thr);

	/* Succeeded: RDP worker thread started. */
	return 0;
}

/*
 * Probes an RDP server up to the end of its TLS handshake and judges its
 * certificate against system CAs and pin, sending no user name or password.
 *
 * Returns 0 with *trust and the SHA-256 fingerprint written into fingerprint,
 * or an errno value: EOPNOTSUPP when the server requires Network Level
 * Authentication, EPROTONOSUPPORT when the server does not support TLS, or
 * the underlying connection or protocol error.
 */
int
rdp_thread_probe(
	const struct rdp_host_entry *target,
	const char *pin,
	unsigned connect_timeout,
	enum rdp_tls_trust *trust,
	char *fingerprint,
	size_t size)
{
	struct rdp_worker w;
	struct rdp_callbacks cb;
	struct rdp_client_config cfg;
	struct kl_socket_wait wait;
	uint8_t rxbuf[4096];
	size_t ready;
	size_t got;
	unsigned timeout_sec;
	int poll_ms;
	int recv_err;
	int feed_rc;
	int rdp_rc;
	int error;

	/* Refuses missing arguments or a fingerprint buffer that is too small. */
	if (target == NULL || target->host_name[0] == '\0' || target->port == 0U)
		return EINVAL;
	if (trust == NULL || fingerprint == NULL || size < RDP_KNOWN_FINGERPRINT)
		return EINVAL;
	*trust = RDP_TLS_TRUST_UNKNOWN;
	fingerprint[0] = '\0';

	/* Prepares a probe-only worker context without credentials or decoder. */
	memset(&w, 0, sizeof(w));
	w.target = *target;
	memset(w.target.user, 0, sizeof(w.target.user));
	memset(w.target.domain, 0, sizeof(w.target.domain));
	OPENSSL_cleanse(w.target.password, sizeof(w.target.password));
	w.verify = RDP_THREAD_VERIFY_PIN;
	if (pin != NULL)
		(void)snprintf(w.pin, sizeof(w.pin), "%s", pin);
	w.probe_only = 1;
	timeout_sec = connect_timeout > 0U ? connect_timeout : RDP_THREAD_DEFAULT_CONNECT_S;

	/* Establishes the TCP connection using the worker's connect helper. */
	error = worker_connect_tcp(&w, timeout_sec);
	if (error != 0)
		return error;

	/* Creates the protocol state machine for X.224 negotiation only. */
	memset(&cb, 0, sizeof(cb));
	cb.send_bytes = worker_send_bytes;
	cb.on_tls_required = worker_on_tls;
	w.client = rdp_client_create(&cb, &w);
	if (w.client == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* Sends X.224 Connection Request under the combined 15-second handshake limit. */
	memset(&cfg, 0, sizeof(cfg));
	cfg.width = 1280U;
	cfg.height = 720U;
	cfg.domain = "";
	cfg.user_name = "";
	cfg.password = "";
	cfg.client_name = "mikuterm";
	w.handshake_deadline_ms = worker_now_ms() + RDP_THREAD_HANDSHAKE_TIMEOUT_MS;
	rdp_rc = rdp_client_connect(w.client, &cfg);
	if (rdp_rc != RDP_OK) {
		error = w.probe_error != 0 ? w.probe_error : EIO;
		goto cleanup;
	}

	/* Waits for X.224 Connection Confirm and completes the TLS probe. */
	error = 0;
	while (w.probe_done == 0 && w.disconnected == 0) {
		error = worker_remaining_ms(w.handshake_deadline_ms,
					    (int)RDP_THREAD_HANDSHAKE_TIMEOUT_MS,
					    &poll_ms);
		if (error != 0)
			break;
		memset(&wait, 0, sizeof(wait));
		wait.socket = w.sock;
		wait.events = KL_SOCKET_READABLE;
		ready = 0U;
		error = kl_socket_poll(&wait, 1U, poll_ms, &ready);
		if (error != 0)
			break;
		if (ready == 0U || wait.ready == 0U) {
			error = ETIMEDOUT;
			break;
		}

		/* Reads available plain X.224 bytes until the TLS callback finishes or fails. */
		for (;;) {
			if (w.probe_done != 0 || w.disconnected != 0)
				break;
			error = worker_remaining_ms(w.handshake_deadline_ms,
						    (int)RDP_THREAD_HANDSHAKE_TIMEOUT_MS,
						    &poll_ms);
			if (error != 0) {
				w.disconnected = 1;
				break;
			}
			got = 0U;
			recv_err = kl_socket_receive(w.sock, rxbuf, sizeof(rxbuf), &got);
			if (recv_err == EAGAIN || recv_err == EWOULDBLOCK)
				break;
			if (recv_err != 0) {
				error = recv_err;
				w.disconnected = 1;
				break;
			}
			if (got == 0U) {
				error = ECONNRESET;
				w.disconnected = 1;
				break;
			}
			feed_rc = rdp_client_feed(w.client, rxbuf, got);
			if (w.probe_done != 0 || w.disconnected != 0)
				break;
			if (feed_rc != RDP_OK) {
				error = worker_feed_error(w.client);
				w.disconnected = 1;
				break;
			}
		}
	}

	/* Extracts the certificate verdict or the recorded probe failure. */
	if (w.probe_done != 0) {
		*trust = w.probe_trust;
		(void)snprintf(fingerprint, size, "%s", w.probe_fingerprint);
		error = 0;
	} else if (w.probe_error != 0) {
		error = w.probe_error;
	} else if (error == 0) {
		error = EPROTO;
	}

cleanup:
	if (w.client != NULL)
		rdp_client_destroy(w.client);
	if (w.ssl != NULL)
		SSL_free(w.ssl);
	if (w.ssl_ctx != NULL)
		SSL_CTX_free(w.ssl_ctx);
	if (w.sock != NULL)
		kl_socket_close(w.sock);

	/* Reports a failed probe. */
	if (error != 0)
		return error;

	/* Succeeded: certificate trust and fingerprint recorded. */
	return 0;
}

/* Worker thread entry point driving TCP, TLS, librdp, and H.264 decode. */
static void
rdp_worker_main(
	void *arg)
{
	struct rdp_thread_args *args;
	struct rdp_worker w;
	struct rdp_callbacks cb;
	struct rdp_client_config cfg;
	struct kl_socket_wait waits[2];
	size_t ready;
	uint8_t rxbuf[16384];
	size_t got;
	int ssl_rc;
	int ssl_err;
	int rdp_rc;
	int closing;
	int error;
	char msg[320];
	char address[RDP_HOSTS_ADDRESS_MAX];

	/* Copies thread arguments into local state and wipes the heap copy of the password. */
	args = (struct rdp_thread_args *)arg;
	memset(&w, 0, sizeof(w));
	w.tab = args->tab;
	w.target = args->target;
	w.decoder_ops = args->decoder_ops;
	w.width = args->target.width > 0U ? args->target.width : 1280U;
	w.height = args->target.height > 0U ? args->target.height : 720U;
	w.verify = args->verify;
	memcpy(w.pin, args->pin, sizeof(w.pin));
	OPENSSL_cleanse(args->target.password, sizeof(args->target.password));
	mikuterm_log("rdp_worker_main: start host=%s port=%u size=%ux%u",
		     w.target.host_name, (unsigned)w.target.port,
		     w.width, w.height);

	/* Opens the waker used by the UI tab to interrupt polls. */
	error = kl_socket_waker_open(&w.waker);
	if (error != 0) {
		mikuterm_log("rdp_worker_main: kl_socket_waker_open failed");
		rdp_tab_end(w.tab, "Failed to create RDP waker.");
		OPENSSL_cleanse(w.target.password, sizeof(w.target.password));
		/* The worker holds no reference yet: it is added by rdp_tab_attach_waker below. */
		free(args);
		return;
	}
	rdp_tab_attach_waker(w.tab, w.waker);

	/* Initializes the H.264 decoder before dialing the server. */
	error = w.decoder_ops->create(&w.decoder_ctx);
	if (error != 0) {
		mikuterm_log("rdp_worker_main: decoder create failed error=%d", error);
		rdp_tab_end(w.tab, "Failed to initialize H.264 decoder.");
		goto cleanup;
	}
	mikuterm_log("rdp_worker_main: decoder initialized");

	/* Connects the TCP socket to the target server. */
	error = worker_connect_tcp(&w, args->connect_timeout);
	if (error != 0) {
		mikuterm_log("rdp_worker_main: worker_connect_tcp failed error=%d", error);
		(void)rdp_hosts_address_text(w.target.host_name, w.target.port,
					     address, sizeof(address));
		snprintf(msg, sizeof(msg), "Could not connect to %s.", address);
		rdp_tab_end(w.tab, msg);
		goto cleanup;
	}
	mikuterm_log("rdp_worker_main: TCP connected");

	/* Creates the librdp client state machine. */
	memset(&cb, 0, sizeof(cb));
	cb.send_bytes = worker_send_bytes;
	cb.on_tls_required = worker_on_tls;
	cb.on_connected = worker_on_connected;
	cb.on_avc_frame = worker_on_avc_frame;
	cb.on_resize = worker_on_resize;
	cb.on_disconnect = worker_on_disconnect;
	w.client = rdp_client_create(&cb, &w);
	if (w.client == NULL) {
		rdp_tab_end(w.tab, "Out of memory creating RDP client.");
		goto cleanup;
	}

	/* Begins X.224 negotiation; librdp keeps its own copy of the password. */
	memset(&cfg, 0, sizeof(cfg));
	cfg.width = w.width;
	cfg.height = w.height;
	cfg.domain = w.target.domain;
	cfg.user_name = w.target.user;
	cfg.password = w.target.password;
	cfg.client_name = "mikuterm";
	w.handshake_deadline_ms = worker_now_ms() + RDP_THREAD_HANDSHAKE_TIMEOUT_MS;
	rdp_rc = rdp_client_connect(w.client, &cfg);
	OPENSSL_cleanse(w.target.password, sizeof(w.target.password));
	if (rdp_rc != RDP_OK) {
		mikuterm_log("rdp_worker_main: rdp_client_connect failed");
		rdp_tab_end(w.tab, "RDP connection handshake failed.");
		goto cleanup;
	}
	mikuterm_log("rdp_worker_main: rdp_client_connect ok, entering loop");

	/* Event loop polling the TCP socket and the UI tab waker. */
	for (;;) {
		closing = rdp_tab_is_closing(w.tab);
		if (w.disconnected != 0 || closing != 0)
			break;
		worker_drain_tab(&w);
		memset(waits, 0, sizeof(waits));
		waits[0].socket = w.sock;
		waits[0].events = KL_SOCKET_READABLE;
		waits[1].waker = w.waker;
		waits[1].events = KL_SOCKET_READABLE;
		ready = 0U;
		error = kl_socket_poll(waits, 2U, 200, &ready);
		if (error != 0 && error != ETIMEDOUT) {
			mikuterm_log("rdp_worker_main: kl_socket_poll error=%d", error);
			break;
		}
		if (waits[0].ready == 0U)
			continue;

		/* Reads all currently available bytes from TLS or raw TCP. */
		for (;;) {
			if (w.disconnected != 0)
				break;
			if (w.tls_active != 0) {
				ssl_rc = SSL_read(w.ssl, rxbuf, (int)sizeof(rxbuf));
				if (ssl_rc <= 0) {
					ssl_err = SSL_get_error(w.ssl, ssl_rc);
					if (ssl_err == SSL_ERROR_WANT_READ ||
					    ssl_err == SSL_ERROR_WANT_WRITE)
						break;
					mikuterm_log("rdp_worker_main: SSL_read rc=%d ssl_err=%d", ssl_rc, ssl_err);
					w.disconnected = 1;
					break;
				}
				got = (size_t)ssl_rc;
			} else {
				got = 0U;
				error = kl_socket_receive(w.sock, rxbuf, sizeof(rxbuf), &got);
				if (error == EAGAIN || error == EWOULDBLOCK)
					break;
				if (error != 0 || got == 0U) {
					mikuterm_log("rdp_worker_main: kl_socket_receive error=%d got=%zu", error, got);
					w.disconnected = 1;
					break;
				}
			}
			rdp_rc = rdp_client_feed(w.client, rxbuf, got);
			if (rdp_rc != RDP_OK) {
				mikuterm_log("rdp_worker_main: rdp_client_feed failed got=%zu", got);
				w.disconnected = 1;
				break;
			}
			if (w.disconnected != 0)
				break;
		}
	}
	closing = rdp_tab_is_closing(w.tab);
	mikuterm_log("rdp_worker_main: loop exited disconnected=%d closing=%d",
		     w.disconnected, closing);
	if (w.tab_ended == 0)
		rdp_tab_end(w.tab, "RDP session closed.");

cleanup:
	OPENSSL_cleanse(w.target.password, sizeof(w.target.password));
	if (w.client != NULL) {
		if (w.tls_active != 0)
			(void)rdp_client_disconnect(w.client);
		rdp_client_destroy(w.client);
	}
	if (w.ssl != NULL)
		SSL_free(w.ssl);
	if (w.ssl_ctx != NULL)
		SSL_CTX_free(w.ssl_ctx);
	if (w.sock != NULL)
		kl_socket_close(w.sock);
	if (w.decoder_ctx != NULL)
		w.decoder_ops->destroy(w.decoder_ctx);
	free(w.frame_buf);
	/* Ownership of w.waker moved to w.tab in rdp_tab_attach_waker; released when the last holder exits. */
	rdp_tab_release(w.tab);
	free(args);
}

/* Returns the monotonic clock in milliseconds. */
static uint64_t
worker_now_ms(void)
{
	/* Converts libkeiland's microsecond clock to milliseconds. */
	return kl_clock_us() / 1000U;
}

/* Computes remaining milliseconds until deadline_ms, or ETIMEDOUT if expired. */
static int
worker_remaining_ms(
	uint64_t deadline_ms,
	int fallback_ms,
	int *timeout_ms)
{
	uint64_t now;
	uint64_t left;

	/* Uses the caller's fallback when no handshake deadline is active. */
	if (deadline_ms == 0U) {
		*timeout_ms = fallback_ms;
		return 0;
	}

	/* Reports a timeout once the deadline has passed. */
	now = worker_now_ms();
	if (now >= deadline_ms)
		return ETIMEDOUT;
	left = deadline_ms - now;
	if (left > (uint64_t)INT_MAX)
		left = (uint64_t)INT_MAX;
	*timeout_ms = (int)left;

	/* Succeeded: *timeout_ms holds the positive remaining wait. */
	return 0;
}

/* Maps an X.224 negotiation refusal or feed failure to an errno value. */
static int
worker_feed_error(
	const struct rdp_client *client)
{
	uint32_t code;
	int refused;

	/* Checks whether the server turned down our X.224 SSL request. */
	code = 0U;
	refused = rdp_client_refusal(client, &code);
	if (refused != 0) {
		if (code == RDP_FAILURE_HYBRID_REQUIRED)
			return EOPNOTSUPP;
		if (code == 0U ||
		    code == RDP_FAILURE_SSL_NOT_ALLOWED ||
		    code == RDP_FAILURE_NO_CERTIFICATE)
			return EPROTONOSUPPORT;
	}

	/* Any other refusal or malformed packet is a protocol error. */
	return EPROTO;
}

/* Resolves and connects a non-blocking TCP socket to the RDP server. */
static int
worker_connect_tcp(
	struct rdp_worker *w,
	unsigned timeout_sec)
{
	struct kl_address addrs[8];
	size_t count;
	size_t i;
	struct kl_socket *s;
	struct kl_socket_wait wait;
	size_t ready;
	int timeout_ms;
	int last_error;
	int error;
	char address[RDP_HOSTS_ADDRESS_MAX];

	/* Writes the server as host and port, for the log. */
	(void)rdp_hosts_address_text(w->target.host_name, w->target.port,
				     address, sizeof(address));
	count = 0U;
	error = kl_socket_resolve(w->target.host_name, w->target.port,
				  KL_ADDRESS_ANY, KL_SOCKET_STREAM, addrs,
				  8U, &count);
	if (error != 0 || count == 0U) {
		mikuterm_log("worker_connect_tcp: kl_socket_resolve(%s) failed error=%d count=%zu",
			     address, error, count);
		return EHOSTUNREACH;
	}
	mikuterm_log("worker_connect_tcp: resolved %zu addr(s) for %s",
		     count, address);

	/* Clamps the connect wait to a valid millisecond int. */
	if (timeout_sec > (unsigned)(INT_MAX / 1000))
		timeout_ms = INT_MAX;
	else
		timeout_ms = (int)(timeout_sec * 1000U);

	/* Tries each resolved address until one connects. */
	last_error = ECONNREFUSED;
	for (i = 0U; i < count; i++) {
		error = kl_socket_open(addrs[i].family, KL_SOCKET_STREAM,
				       KL_SOCKET_NONBLOCKING, &s);
		if (error != 0) {
			mikuterm_log("worker_connect_tcp: kl_socket_open[%zu] failed error=%d", i, error);
			last_error = error;
			continue;
		}
		error = kl_socket_connect(s, &addrs[i]);
		if (error == EINPROGRESS || error == EWOULDBLOCK) {
			memset(&wait, 0, sizeof(wait));
			wait.socket = s;
			wait.events = KL_SOCKET_WRITABLE;
			ready = 0U;
			error = kl_socket_poll(&wait, 1U, timeout_ms, &ready);
			if (error == 0) {
				if (ready == 0U || wait.ready == 0U) {
					error = ETIMEDOUT;
				} else {
					error = kl_socket_connect_result(s);
					if (error == 0 && (wait.ready & KL_SOCKET_FAILED) != 0U)
						error = EIO;
				}
			}
		}
		if (error == 0) {
			(void)kl_socket_set_option(s, KL_SOCKET_NO_DELAY, 1);
			w->sock = s;
			return 0;
		}
		mikuterm_log("worker_connect_tcp: connect[%zu] failed error=%d", i, error);
		last_error = error;
		kl_socket_close(s);
	}

	/* Reports the last connection error when no address answered. */
	return last_error;
}

/* Sends raw or TLS-encrypted bytes on the worker's TCP socket. */
static int
worker_send_bytes(
	void *user,
	const uint8_t *data,
	size_t len)
{
	struct rdp_worker *w;
	size_t off;
	size_t sent;
	int rc;
	int poll_ms;
	int limit_ms;
	struct kl_socket_wait wait;
	size_t ready;
	int error;

	/* Writes all bytes, polling when the non-blocking socket fills. */
	w = (struct rdp_worker *)user;
	off = 0U;
	while (off < len) {
		if (w->tls_active != 0) {
			rc = SSL_write(w->ssl, data + off, (int)(len - off));
			if (rc > 0) {
				off += (size_t)rc;
				continue;
			}
			rc = SSL_get_error(w->ssl, rc);
			if (rc != SSL_ERROR_WANT_WRITE &&
			    rc != SSL_ERROR_WANT_READ) {
				w->probe_error = EIO;
				return -1;
			}
		} else {
			sent = 0U;
			error = kl_socket_send(w->sock, data + off, len - off, &sent);
			if (error == 0) {
				off += sent;
				continue;
			}
			if (error != EAGAIN && error != EWOULDBLOCK) {
				w->probe_error = error;
				return -1;
			}
		}

		/* Respects the handshake deadline during probe or negotiation. */
		poll_ms = RDP_THREAD_SEND_TIMEOUT_MS;
		if (w->handshake_deadline_ms != 0U) {
			error = worker_remaining_ms(w->handshake_deadline_ms,
						    RDP_THREAD_SEND_TIMEOUT_MS,
						    &limit_ms);
			if (error != 0) {
				w->probe_error = error;
				return -1;
			}
			if (limit_ms < poll_ms)
				poll_ms = limit_ms;
		}
		memset(&wait, 0, sizeof(wait));
		wait.socket = w->sock;
		wait.events = KL_SOCKET_WRITABLE;
		ready = 0U;
		error = kl_socket_poll(&wait, 1U, poll_ms, &ready);
		if (error != 0) {
			w->probe_error = error;
			return -1;
		}
		if (ready == 0U || wait.ready == 0U) {
			w->probe_error = ETIMEDOUT;
			return -1;
		}
	}

	/* Succeeded: all bytes sent. */
	return 0;
}

/* Performs the TLS client handshake and certificate verification after X.224 confirm. */
static void
worker_on_tls(
	void *user)
{
	struct rdp_worker *w;
	enum rdp_tls_trust trust;
	char fingerprint[RDP_KNOWN_FINGERPRINT];
	struct kl_socket_wait waits[2];
	size_t wait_count;
	size_t ready;
	int poll_ms;
	int rc;
	int err;
	int closing;
	int rdp_rc;
	int error;

	/* Creates the TLS context and per-connection state via shared rdp-tls. */
	w = (struct rdp_worker *)user;
	mikuterm_log("worker_on_tls: starting TLS handshake");
	w->ssl_ctx = rdp_tls_context_new();
	if (w->ssl_ctx == NULL) {
		mikuterm_log("worker_on_tls: rdp_tls_context_new failed");
		w->probe_error = ENOMEM;
		w->disconnected = 1;
		return;
	}
	w->ssl = rdp_tls_new(w->ssl_ctx, w->target.host_name);
	if (w->ssl == NULL) {
		mikuterm_log("worker_on_tls: rdp_tls_new failed");
		w->probe_error = ENOMEM;
		w->disconnected = 1;
		return;
	}
	(void)SSL_set_fd(w->ssl, (int)kl_socket_native(w->sock));

	/* Drives the non-blocking TLS handshake within the handshake time limit. */
	for (;;) {
		if (w->tab != NULL) {
			closing = rdp_tab_is_closing(w->tab);
			if (closing != 0) {
				w->disconnected = 1;
				return;
			}
		}
		rc = SSL_connect(w->ssl);
		if (rc == 1)
			break;
		err = SSL_get_error(w->ssl, rc);
		if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
			mikuterm_log("worker_on_tls: SSL_connect failed rc=%d ssl_err=%d", rc, err);
			w->probe_error = EPROTO;
			w->disconnected = 1;
			return;
		}
		error = worker_remaining_ms(w->handshake_deadline_ms,
					    (int)RDP_THREAD_HANDSHAKE_TIMEOUT_MS,
					    &poll_ms);
		if (error != 0) {
			mikuterm_log("worker_on_tls: TLS handshake timed out");
			w->probe_error = error;
			w->disconnected = 1;
			return;
		}
		memset(waits, 0, sizeof(waits));
		waits[0].socket = w->sock;
		waits[0].events = (err == SSL_ERROR_WANT_WRITE) ?
				  KL_SOCKET_WRITABLE : KL_SOCKET_READABLE;
		wait_count = 1U;
		if (w->waker != NULL) {
			waits[1].waker = w->waker;
			waits[1].events = KL_SOCKET_READABLE;
			wait_count = 2U;
		}
		ready = 0U;
		error = kl_socket_poll(waits, wait_count, poll_ms, &ready);
		if (error != 0) {
			mikuterm_log("worker_on_tls: kl_socket_poll failed error=%d", error);
			w->probe_error = error;
			w->disconnected = 1;
			return;
		}
		if (ready == 0U) {
			mikuterm_log("worker_on_tls: kl_socket_poll timed out during SSL_connect");
			w->probe_error = ETIMEDOUT;
			w->disconnected = 1;
			return;
		}
	}

	/* In probe mode, judges the certificate and closes without advancing RDP. */
	if (w->probe_only != 0) {
		error = rdp_tls_judge(w->ssl,
				      w->pin,
				      &w->probe_trust,
				      w->probe_fingerprint,
				      sizeof(w->probe_fingerprint));
		(void)SSL_shutdown(w->ssl);
		if (error != 0) {
			w->probe_error = error;
			w->disconnected = 1;
			return;
		}
		w->probe_done = 1;
		w->disconnected = 1;
		return;
	}

	/* In pinned worker mode, verifies the certificate before sending any RDP data. */
	if (w->verify == RDP_THREAD_VERIFY_PIN) {
		trust = RDP_TLS_TRUST_UNKNOWN;
		fingerprint[0] = '\0';
		error = rdp_tls_judge(w->ssl,
				      w->pin,
				      &trust,
				      fingerprint,
				      sizeof(fingerprint));
		if (error != 0 ||
		    (trust != RDP_TLS_TRUST_CA && trust != RDP_TLS_TRUST_PIN)) {
			mikuterm_log("worker_on_tls: certificate rejected error=%d trust=%d",
				     error, (int)trust);
			(void)SSL_shutdown(w->ssl);
			rdp_tab_end(w->tab, "The computer's certificate is not the one accepted.");
			w->tab_ended = 1;
			w->disconnected = 1;
			return;
		}
	}

	/* Handshake and verification succeeded; proceeds to MCS over TLS. */
	w->tls_active = 1;
	w->handshake_deadline_ms = 0U;
	mikuterm_log("worker_on_tls: TLS handshake complete");
	rdp_rc = rdp_client_tls_established(w->client);
	if (rdp_rc != RDP_OK) {
		mikuterm_log("worker_on_tls: rdp_client_tls_established failed");
		w->disconnected = 1;
	}
}

/* Updates status when the RDP session completes capability negotiation. */
static void
worker_on_connected(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct rdp_worker *w;
	int valid;

	/* Closes the session if the reported dimensions are out of range. */
	w = (struct rdp_worker *)user;
	valid = worker_size_valid(width, height);
	if (valid == 0) {
		w->disconnected = 1;
		return;
	}

	/* Marks the session connected and publishes the status to the UI tab. */
	mikuterm_log("worker_on_connected: %ux%u", width, height);
	w->connected = 1;
	w->width = width;
	w->height = height;
	rdp_tab_set_status(w->tab, "Connected");
}

/* Decodes an incoming H.264 AVC frame and publishes it to the RDP tab. */
static void
worker_on_avc_frame(
	void *user,
	uint32_t frame_id,
	uint16_t codec_id,
	const struct rdp_avc_stream *avc)
{
	struct rdp_worker *w;
	uint32_t width;
	uint32_t height;
	uint32_t *nb;
	size_t need;
	size_t bytes;
	uint32_t dec_w;
	uint32_t dec_h;
	int valid;
	int error;

	UNUSED_PARAMETER(codec_id);

	/* Ignores empty frames. */
	w = (struct rdp_worker *)user;
	if (avc->luma.data == NULL || avc->luma.data_len == 0U)
		return;

	/* Snapshots and validates the current surface dimensions. */
	width = w->width;
	height = w->height;
	valid = worker_size_valid(width, height);
	if (valid == 0) {
		w->disconnected = 1;
		return;
	}

	/* Computes the required framebuffer size in bytes. */
	need = (size_t)width * (size_t)height;
	if (need > SIZE_MAX / sizeof(*w->frame_buf)) {
		w->disconnected = 1;
		return;
	}
	bytes = need * sizeof(*w->frame_buf);

	/* Grows the output framebuffer if the remote resolution increased. */
	if (need > w->frame_cap) {
		nb = (uint32_t *)realloc(w->frame_buf, bytes);
		if (nb == NULL)
			return;
		w->frame_buf = nb;
		w->frame_cap = need;
	}

	/* Refuses to decode without a large enough output buffer. */
	if (w->frame_buf == NULL || w->frame_cap < need)
		return;

	/* Decodes the H.264 stream and posts the resulting pixels to the tab. */
	dec_w = width;
	dec_h = height;
	error = w->decoder_ops->decode(w->decoder_ctx, avc->luma.data,
				       avc->luma.data_len, w->frame_buf,
				       width, height, &dec_w, &dec_h);
	if (w->avc_log_count < 10U || error != 0) {
		w->avc_log_count++;
		mikuterm_log("worker_on_avc_frame: fid=%u len=%zu w=%ux%u dec=%ux%u err=%d",
			     frame_id, avc->luma.data_len, width, height,
			     dec_w, dec_h, error);
	}
	if (error == 0)
		(void)rdp_tab_put_frame(w->tab, w->frame_buf, width, height);
	(void)rdp_client_send_frame_ack(w->client, frame_id, 0U);
}

/* Updates the worker's target surface dimensions on server resize. */
static void
worker_on_resize(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct rdp_worker *w;
	int valid;

	/* Closes the session if the resized dimensions are out of range. */
	w = (struct rdp_worker *)user;
	valid = worker_size_valid(width, height);
	if (valid == 0) {
		w->disconnected = 1;
		return;
	}

	/* Records the resized framebuffer dimensions. */
	w->width = width;
	w->height = height;
}

/* Marks the worker loop for exit on server disconnect. */
static void
worker_on_disconnect(
	void *user,
	uint32_t error_info)
{
	struct rdp_worker *w;

	/* Forgets the cached password if authentication failed before connect. */
	w = (struct rdp_worker *)user;
	mikuterm_log("worker_on_disconnect: connected=%d error_info=0x%x", w->connected, error_info);
	if (w->connected == 0 && error_info != 0U)
		mikuterm_rdp_password_forget(w->target.host_name, w->target.port, w->target.user);
	w->disconnected = 1;
}

/* Drains queued user inputs and resize requests from the UI tab. */
static void
worker_drain_tab(
	struct rdp_worker *w)
{
	struct rdp_tab_input in;
	uint32_t rw;
	uint32_t rh;
	int connected;
	int has_input;
	int has_resize;

	/* Sends queued inputs only once the RDP session is active. */
	connected = rdp_client_is_connected(w->client);
	if (connected == 0)
		return;

	/* Drains all pending keyboard, Unicode, mouse, and sync inputs. */
	for (;;) {
		has_input = rdp_tab_take_input(w->tab, &in);
		if (has_input == 0)
			break;
		if (in.kind == RDP_TAB_IN_KEY)
			(void)rdp_client_send_key(w->client, in.code, in.flags);
		else if (in.kind == RDP_TAB_IN_UNICODE)
			(void)rdp_client_send_unicode(w->client, in.code, in.flags);
		else if (in.kind == RDP_TAB_IN_MOUSE)
			(void)rdp_client_send_mouse(w->client, in.flags, in.x, in.y);
		else if (in.kind == RDP_TAB_IN_SYNC)
			(void)rdp_client_send_sync(w->client, in.flags);
	}

	/* Forwards any pending window resize request. */
	has_resize = rdp_tab_take_resize(w->tab, &rw, &rh);
	if (has_resize != 0)
		(void)rdp_client_request_resize(w->client, rw, rh);
}

/* Reports whether width and height are within the supported pixel range. */
static int
worker_size_valid(
	uint32_t width,
	uint32_t height)
{
	/* Rejects values below the minimum or above the maximum side length. */
	if (width < RDP_MIN_DIMENSION || width > RDP_MAX_DIMENSION)
		return 0;
	if (height < RDP_MIN_DIMENSION || height > RDP_MAX_DIMENSION)
		return 0;

	/* Succeeded: both dimensions are in range. */
	return 1;
}
