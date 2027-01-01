/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of mikuterm's RDP certificate probing, worker verification, and
 * launch-screen certificate prompt against loopback servers on 127.0.0.1.
 *
 * Built and run by tests/rdp-terminal-certificate-host-test.sh with
 * -Wl,--wrap=rdp_tls_context_new and -Wl,--wrap=rdp_tls_judge so the test
 * loads its generated CA without modifying production code and verifies that
 * RDP_THREAD_VERIFY_NONE never invokes rdp_tls_judge.
 *
 *   rdp-terminal-certificate-host-test CERTDIR OUTDIR LEAF_FP SELF_FP OTHER_FP
 */

#include "apps/terminal/common/ssh-thread.c"

#include "userland/desktop/librdp/rdp-internal.h"

#include <ssl/ssl.h>

#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Credentials carried by worker tests; never sent before certificate trust. */
#define TEST_USER	"rdp-test-user"
#define TEST_PASSWORD	"Pa55-Secret-Term9"

/* How the loopback test server behaves on one accepted connection. */
enum srv_mode {
	SRV_SESSION,		/* Full RDP server over TLS. */
	SRV_FAILURE,		/* X.224 Negotiation Failure with code. */
	SRV_NO_NEG,		/* X.224 CC without negotiation payload. */
	SRV_RDP_ONLY,		/* X.224 CC selecting PROTOCOL_RDP (0). */
	SRV_GARBAGE_TLS,	/* X.224 CC SSL, then non-TLS bytes. */
	SRV_SILENT_X224,	/* Accepts TCP and sends nothing. */
	SRV_SILENT_TLS		/* Sends X.224 CC SSL and then nothing. */
};

/* Loopback test server state for one test case. */
struct test_server {
	enum srv_mode mode;
	const char *cert_name;
	uint32_t code;
	int listen_fd;
	uint16_t port;
	pthread_t thread;
	atomic_int stop;
	atomic_int accepted;
	atomic_int tls_handshake_ok;
	atomic_int auth_seen;
	atomic_int connected;
	atomic_size_t tls_bytes;
	int fd;
	SSL_CTX *ctx;
	SSL *ssl;
	int tls;
	struct rdp_server *rdp;
};

/* Scripted user answers and captured output for thread_rdp_certificate_run. */
struct fake_io {
	const char *answers[16];
	int answer_errors[16];
	unsigned answer_count;
	unsigned ask_calls;
	char prompts[16][256];
	char output[16384];
	size_t output_len;
	char last_status[LAUNCH_STATUS_MAX];
};

/* Paths and expected fingerprints passed from the test script. */
static const char *test_cert_dir;
static const char *test_out_dir;
static const char *test_leaf_fp;
static const char *test_self_fp;
static const char *test_other_fp;

/* Controls whether __wrap_rdp_tls_context_new loads the generated test CA. */
static atomic_int test_use_ca;

/* Counts calls to rdp_tls_judge across threads. */
static atomic_int test_judge_calls;

/* Protects tab post notifications so worker tests wait cleanly without busy loops. */
static pthread_mutex_t post_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t post_cv = PTHREAD_COND_INITIALIZER;

/* Counter ensuring each subtest uses an isolated XDG_CONFIG_HOME folder. */
static unsigned test_folder_seq;

/* Failure count reported at the end of the run. */
static unsigned test_failures;

extern SSL_CTX *__real_rdp_tls_context_new(void);
extern int __real_rdp_tls_judge(SSL *ssl, const char *pin, enum rdp_tls_trust *trust, char *fingerprint, size_t size);
SSL_CTX *__wrap_rdp_tls_context_new(void);
int __wrap_rdp_tls_judge(SSL *ssl, const char *pin, enum rdp_tls_trust *trust, char *fingerprint, size_t size);

static int dummy_dec_create(void **ctx);
static int dummy_dec_decode(void *ctx, const uint8_t *nal, size_t nal_len, uint32_t *out, uint32_t width, uint32_t height, uint32_t *out_w, uint32_t *out_h);
static void dummy_dec_destroy(void *ctx);

/* Minimal H.264 decoder stand-in for worker connection tests. */
static const struct rdp_decoder_ops dummy_decoder_ops = {
	dummy_dec_create,
	dummy_dec_destroy,
	dummy_dec_decode
};

static void check_cond(int ok, const char *label);
static int listen_loopback(uint16_t *port);
static void server_start(struct test_server *srv, enum srv_mode mode, const char *cert_name, uint32_t code);
static void server_stop(struct test_server *srv);
static void *server_main(void *arg);
static void server_confirm(struct test_server *srv, uint8_t type, uint32_t value, int negotiation);
static int server_send(void *user, const uint8_t *data, size_t len);
static void server_on_auth(void *user, const char *domain, const char *name, const char *password);
static void server_on_connected(void *user, uint32_t width, uint32_t height);
static void server_drain(struct test_server *srv);
static void make_entry(struct rdp_host_entry *entry, const char *host, uint16_t port);
static int wait_tab_done_or_connected(struct rdp_tab *tab, struct test_server *srv, int wait_connected, int timeout_ms);
static void fake_io_init(struct fake_io *fio);
static void fake_io_say(void *user, const char *text);
static void fake_io_status(void *user, const char *text);
static int fake_io_ask(void *user, const char *prompt, unsigned kind, char *answer, size_t size);
static void setup_fresh_folder(char *folder_out, size_t folder_size);
static void write_text_file(const char *path, const char *text);
static char *read_text_file(const char *path, size_t *size_out);
static void test_probe_trusts(void);
static void test_probe_errors(void);
static void test_worker_pin_and_none(void);
static void test_prompt_and_known_hosts(void);

/*
 * Runs all terminal RDP certificate host tests.
 */
int
main(
	int argc,
	char **argv)
{
	/* Validates test arguments from the shell harness. */
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc != 6) {
		fprintf(stderr, "usage: %s CERTDIR OUTDIR LEAF_FP SELF_FP OTHER_FP\n", argv[0]);
		return 2;
	}

	/* A write to a closed connection must not end the test. */
	signal(SIGPIPE, SIG_IGN);
	test_cert_dir = argv[1];
	test_out_dir = argv[2];
	test_leaf_fp = argv[3];
	test_self_fp = argv[4];
	test_other_fp = argv[5];

	/* Runs probe, worker, and launch-prompt suites. */
	test_probe_trusts();
	test_probe_errors();
	test_worker_pin_and_none();
	test_prompt_and_known_hosts();

	/* Reports aggregate pass/fail summary. */
	if (test_failures != 0U) {
		printf("rdp-terminal-certificate: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: all certificate tests passed. */
	printf("rdp-terminal-certificate: PASS\n");
	return 0;
}

/*
 * Wraps rdp_tls_context_new to load the test CA when enabled by a case.
 */
SSL_CTX *
__wrap_rdp_tls_context_new(void)
{
	SSL_CTX *ctx;
	char ca_path[1024];
	int use_ca;
	int loaded;

	/* Builds the real client context first. */
	ctx = __real_rdp_tls_context_new();
	if (ctx == NULL)
		return NULL;

	/* Optionally adds the test CA certificate to the context's store. */
	use_ca = atomic_load(&test_use_ca);
	if (use_ca != 0) {
		(void)snprintf(ca_path, sizeof(ca_path), "%s/ca.pem", test_cert_dir);
		loaded = SSL_CTX_load_verify_locations(ctx, ca_path, NULL);
		if (loaded != 1) {
			SSL_CTX_free(ctx);
			return NULL;
		}
	}

	/* Succeeded: returns the context. */
	return ctx;
}

/*
 * Wraps rdp_tls_judge to count invocations across worker and probe tests.
 */
int
__wrap_rdp_tls_judge(
	SSL *ssl,
	const char *pin,
	enum rdp_tls_trust *trust,
	char *fingerprint,
	size_t size)
{
	int error;

	/* Counts the call before delegating to the real judgement function. */
	atomic_fetch_add(&test_judge_calls, 1);
	error = __real_rdp_tls_judge(ssl, pin, trust, fingerprint, size);
	if (error != 0)
		return error;

	/* Succeeded: judgement completed. */
	return 0;
}

/*
 * Provides the monotonic clock in microseconds for rdp-thread.c and rdp-tab.c.
 */
uint64_t
kl_clock_us(void)
{
	struct timespec ts;

	/* Reads CLOCK_MONOTONIC. */
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

/*
 * Wakes waiters when the RDP tab publishes a status or end notification.
 */
int
kl_app_post(
	struct kl_app *app,
	uint32_t code,
	void *data)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(code);
	UNUSED_PARAMETER(data);

	/* Broadcasts to worker test waiters. */
	pthread_mutex_lock(&post_mu);
	pthread_cond_broadcast(&post_cv);
	pthread_mutex_unlock(&post_mu);

	/* Succeeded: post recorded. */
	return 0;
}

/*
 * Captures logs in the host test without writing files or leaking credentials.
 */
void
mikuterm_log(
	const char *format,
	...)
{
	UNUSED_PARAMETER(format);
}

/*
 * Stand-in for credential cache eviction on auth failure.
 */
void
mikuterm_rdp_password_forget(
	const char *host,
	uint16_t port,
	const char *user)
{
	UNUSED_PARAMETER(host);
	UNUSED_PARAMETER(port);
	UNUSED_PARAMETER(user);
}

/*
 * Stand-in for cursor visibility referenced by rdp-tab's view ops table.
 */
void
terminal_window_set_cursor_hidden(
	struct terminal_window *window,
	int hidden)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(hidden);
}

/* Creates a dummy decoder handle. */
static int
dummy_dec_create(
	void **ctx)
{
	/* Allocates a minimal non-NULL marker. */
	*ctx = calloc(1U, 1U);
	if (*ctx == NULL)
		return ENOMEM;

	/* Succeeded: dummy decoder ready. */
	return 0;
}

/* Accepts encoded frames without decoding. */
static int
dummy_dec_decode(
	void *ctx,
	const uint8_t *nal,
	size_t nal_len,
	uint32_t *out,
	uint32_t width,
	uint32_t height,
	uint32_t *out_w,
	uint32_t *out_h)
{
	UNUSED_PARAMETER(ctx);
	UNUSED_PARAMETER(nal);
	UNUSED_PARAMETER(nal_len);
	UNUSED_PARAMETER(out);

	/* Reports the requested dimensions unchanged. */
	if (out_w != NULL)
		*out_w = width;

	/* And the height. */
	if (out_h != NULL)
		*out_h = height;

	/* Succeeded: dummy decode complete. */
	return 0;
}

/* Frees the dummy decoder handle. */
static void
dummy_dec_destroy(
	void *ctx)
{
	free(ctx);
}

/* Records a failed assertion without aborting the remaining test cases. */
static void
check_cond(
	int ok,
	const char *label)
{
	if (ok == 0) {
		test_failures++;
		printf("FAIL: %s\n", label);
	}
}

/* Opens an ephemeral loopback TCP listener on 127.0.0.1. */
static int
listen_loopback(
	uint16_t *port)
{
	struct sockaddr_in sin;
	socklen_t slen;
	int fd;
	int one;

	/* Creates and binds the listening socket. */
	fd = socket(AF_INET, SOCK_STREAM, 0);
	assert(fd >= 0);
	one = 1;
	(void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sin.sin_port = 0;
	assert(bind(fd, (struct sockaddr *)&sin, sizeof(sin)) == 0);
	assert(listen(fd, 4) == 0);
	slen = sizeof(sin);
	assert(getsockname(fd, (struct sockaddr *)&sin, &slen) == 0);
	*port = ntohs(sin.sin_port);

	/* Succeeded: listening socket ready. */
	return fd;
}

/* Starts a background loopback server configured for one connection. */
static void
server_start(
	struct test_server *srv,
	enum srv_mode mode,
	const char *cert_name,
	uint32_t code)
{
	char path[1024];

	/* Initializes the server record and loads its certificate if TLS is used. */
	memset(srv, 0, sizeof(*srv));
	srv->mode = mode;
	srv->cert_name = cert_name;
	srv->code = code;
	srv->fd = -1;
	srv->listen_fd = listen_loopback(&srv->port);
	atomic_init(&srv->stop, 0);
	atomic_init(&srv->accepted, 0);
	atomic_init(&srv->tls_handshake_ok, 0);
	atomic_init(&srv->auth_seen, 0);
	atomic_init(&srv->connected, 0);
	atomic_init(&srv->tls_bytes, 0U);
	if (mode == SRV_SESSION) {
		srv->ctx = SSL_CTX_new(TLS_server_method());
		assert(srv->ctx != NULL);
		(void)snprintf(path, sizeof(path), "%s/%s.pem", test_cert_dir, cert_name);
		assert(SSL_CTX_use_certificate_file(srv->ctx, path, SSL_FILETYPE_PEM) == 1);
		(void)snprintf(path, sizeof(path), "%s/%s.key", test_cert_dir, cert_name);
		assert(SSL_CTX_use_PrivateKey_file(srv->ctx, path, SSL_FILETYPE_PEM) == 1);
	}

	assert(pthread_create(&srv->thread, NULL, server_main, srv) == 0);
}

/* Stops the background server and releases its resources. */
static void
server_stop(
	struct test_server *srv)
{
	/* Signals shutdown and joins the server thread. */
	atomic_store(&srv->stop, 1);
	assert(pthread_join(srv->thread, NULL) == 0);
	if (srv->listen_fd >= 0)
		close(srv->listen_fd);

	/* Frees what the server made. */
	if (srv->ssl != NULL)
		SSL_free(srv->ssl);

	/* The server context. */
	if (srv->ctx != NULL)
		SSL_CTX_free(srv->ctx);

	/* The RDP server. */
	if (srv->rdp != NULL)
		rdp_server_destroy(srv->rdp);

	/* The connection. */
	if (srv->fd >= 0)
		close(srv->fd);
}

/* Server thread driving one test scenario on 127.0.0.1. */
static void *
server_main(
	void *arg)
{
	struct test_server *srv;
	struct pollfd pfd;
	struct rdp_callbacks cb;
	unsigned char buf[16384];
	int ready;
	int got;
	int need_tls;
	int accepted;
	int pending;
	int stopped;
	int error;

	/* Waits for one incoming client connection or stop signal. */
	srv = (struct test_server *)arg;
	pfd.fd = srv->listen_fd;
	pfd.events = POLLIN;
	for (;;) {
		ready = poll(&pfd, 1, 20);
		if (ready > 0)
			break;

		/* Gives up when the test stops the server first. */
		stopped = atomic_load(&srv->stop);
		if (stopped != 0)
			return NULL;
	}

	/* Takes the one connection. */
	srv->fd = accept(srv->listen_fd, NULL, NULL);
	if (srv->fd < 0)
		return NULL;

	/* The client is here. */
	atomic_store(&srv->accepted, 1);

	/* Handles non-TLS or broken server modes. */
	if (srv->mode != SRV_SESSION) {
		pfd.fd = srv->fd;
		pfd.events = POLLIN;
		stopped = atomic_load(&srv->stop);
		while (stopped == 0) {
			ready = poll(&pfd, 1, 20);
			if (ready > 0)
				break;

			/* Looks again for the test's stop. */
			stopped = atomic_load(&srv->stop);
		}

		/* A stopped server answers nothing. */
		stopped = atomic_load(&srv->stop);
		if (stopped != 0)
			return NULL;

		/* Reads the connection request and answers as the mode says. */
		got = (int)recv(srv->fd, buf, sizeof(buf), 0);
		if (got <= 0)
			return NULL;

		/* Answers as the mode says. */
		if (srv->mode == SRV_FAILURE)
			server_confirm(srv, 0x03U, srv->code, 1);
		else if (srv->mode == SRV_NO_NEG)
			server_confirm(srv, 0U, 0U, 0);
		else if (srv->mode == SRV_RDP_ONLY)
			server_confirm(srv, 0x02U, RDP_NEG_PROTO_RDP, 1);
		else if (srv->mode == SRV_SILENT_TLS)
			server_confirm(srv, 0x02U, RDP_NEG_PROTO_SSL, 1);
		else if (srv->mode == SRV_GARBAGE_TLS) {
			server_confirm(srv, 0x02U, RDP_NEG_PROTO_SSL, 1);
			got = (int)recv(srv->fd, buf, sizeof(buf), 0);
			if (got > 0)
				(void)send(srv->fd, "HTTP/1.1 400 Bad Request\r\n\r\n", 28U, MSG_NOSIGNAL);
		}

		/* Reads until the client goes. */
		server_drain(srv);
		return NULL;
	}

	/* Runs the full librdp server over TLS and counts bytes received over TLS. */
	memset(&cb, 0, sizeof(cb));
	cb.send_bytes = server_send;
	cb.on_auth_request = server_on_auth;
	cb.on_connected = server_on_connected;
	srv->rdp = rdp_server_create(&cb, srv, NULL);
	assert(srv->rdp != NULL);
	pfd.fd = srv->fd;
	pfd.events = POLLIN;
	for (;;) {
		/* Stops when the test asks. */
		stopped = atomic_load(&srv->stop);
		if (stopped != 0)
			break;

		/* Starts TLS when the protocol calls for it. */
		need_tls = rdp_server_needs_tls(srv->rdp);
		if (need_tls != 0 && srv->tls == 0) {
			srv->ssl = SSL_new(srv->ctx);
			assert(srv->ssl != NULL);
			assert(SSL_set_fd(srv->ssl, srv->fd) == 1);
			accepted = SSL_accept(srv->ssl);
			if (accepted != 1)
				return NULL;

			/* TLS is up. */
			srv->tls = 1;
			atomic_store(&srv->tls_handshake_ok, 1);
			assert(rdp_server_tls_established(srv->rdp) == RDP_OK);
		}

		/* Says whether TLS already holds bytes. */
		pending = 0;
		if (srv->tls != 0)
			pending = SSL_pending(srv->ssl);

		/* Waits for bytes unless TLS already holds some. */
		if (pending == 0) {
			ready = poll(&pfd, 1, 20);
			if (ready <= 0)
				continue;
		}

		/* Reads what came. */
		if (srv->tls != 0) {
			got = SSL_read(srv->ssl, buf, (int)sizeof(buf));
			if (got > 0)
				atomic_fetch_add(&srv->tls_bytes, (size_t)got);
		} else {
			got = (int)recv(srv->fd, buf, sizeof(buf), 0);
		}

		/* The client has gone. */
		if (got <= 0)
			return NULL;

		/* Gives it to librdp. */
		error = rdp_server_feed(srv->rdp, buf, (size_t)got);
		if (error != RDP_OK)
			break;
	}

	/* Closes the server side cleanly. */
	if (srv->ssl != NULL)
		(void)SSL_shutdown(srv->ssl);

	/* No more to send. */
	(void)shutdown(srv->fd, SHUT_WR);
	server_drain(srv);
	return NULL;
}

/* Sends a raw X.224 Connection Confirm packet with optional RDP_NEG_RSP/FAILURE. */
static void
server_confirm(
	struct test_server *srv,
	uint8_t type,
	uint32_t value,
	int negotiation)
{
	uint8_t pkt[19];
	size_t len;

	/* Encodes TPKT + X.224 CC, optionally followed by the 8-byte negotiation structure. */
	memset(pkt, 0, sizeof(pkt));
	len = negotiation != 0 ? 19U : 11U;
	pkt[0] = 3U;
	pkt[1] = 0U;
	pkt[2] = (uint8_t)(len >> 8);
	pkt[3] = (uint8_t)(len & 0xFFU);
	pkt[4] = (uint8_t)(len - 5U);
	pkt[5] = 0xD0U;
	if (negotiation != 0) {
		pkt[11] = type;
		pkt[12] = 0U;
		pkt[13] = 8U;
		pkt[14] = 0U;
		pkt[15] = (uint8_t)(value & 0xFFU);
		pkt[16] = (uint8_t)((value >> 8) & 0xFFU);
		pkt[17] = (uint8_t)((value >> 16) & 0xFFU);
		pkt[18] = (uint8_t)((value >> 24) & 0xFFU);
	}

	/* Sends it. */
	(void)send(srv->fd, pkt, len, MSG_NOSIGNAL);
}

/* Sends server bytes over plain TCP or TLS. */
static int
server_send(
	void *user,
	const uint8_t *data,
	size_t len)
{
	struct test_server *srv;
	size_t off;
	ssize_t n;

	/* Writes the complete buffer to the peer. */
	srv = (struct test_server *)user;
	off = 0U;
	while (off < len) {
		if (srv->tls != 0)
			n = (ssize_t)SSL_write(srv->ssl, data + off, (int)(len - off));
		else
			n = send(srv->fd, data + off, len - off, MSG_NOSIGNAL);

		/* Stops on a failed write. */
		if (n <= 0)
			return -1;

		/* On to what is left. */
		off += (size_t)n;
	}

	/* Succeeded: all bytes written. */
	return 0;
}

/* Accepts client authentication in full-session tests and records that it arrived. */
static void
server_on_auth(
	void *user,
	const char *domain,
	const char *name,
	const char *password)
{
	struct test_server *srv;

	UNUSED_PARAMETER(domain);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(password);

	/* Notes that credentials reached the server and approves logon. */
	srv = (struct test_server *)user;
	atomic_store(&srv->auth_seen, 1);
	(void)rdp_server_accept_auth(srv->rdp);
}

/* Records that the client completed full RDP capability negotiation. */
static void
server_on_connected(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct test_server *srv;

	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);

	/* Marks connected and wakes worker test waiters. */
	srv = (struct test_server *)user;
	atomic_store(&srv->connected, 1);
	pthread_mutex_lock(&post_mu);
	pthread_cond_broadcast(&post_cv);
	pthread_mutex_unlock(&post_mu);
}

/* Drains any remaining client bytes until peer close or test stop. */
static void
server_drain(
	struct test_server *srv)
{
	struct pollfd pfd;
	unsigned char buf[1024];
	int ready;
	int stopped;
	ssize_t got;

	/* Waits briefly for peer EOF without hanging if the test stops. */
	pfd.fd = srv->fd;
	pfd.events = POLLIN;
	for (;;) {
		/* Stops when the test asks. */
		stopped = atomic_load(&srv->stop);
		if (stopped != 0)
			break;

		/* Waits for more bytes. */
		ready = poll(&pfd, 1, 20);
		if (ready <= 0)
			continue;

		/* Reads and counts what came. */
		if (srv->tls != 0) {
			got = (ssize_t)SSL_read(srv->ssl, buf, (int)sizeof(buf));
			if (got > 0)
				atomic_fetch_add(&srv->tls_bytes, (size_t)got);
		} else {
			got = recv(srv->fd, buf, sizeof(buf), 0);
		}

		/* The client has gone. */
		if (got <= 0)
			break;
	}
}

/* Populates a host entry targeting host:port with test credentials. */
static void
make_entry(
	struct rdp_host_entry *entry,
	const char *host,
	uint16_t port)
{
	memset(entry, 0, sizeof(*entry));
	(void)snprintf(entry->name, sizeof(entry->name), "%s", host);
	(void)snprintf(entry->host_name, sizeof(entry->host_name), "%s", host);
	entry->port = port;
	(void)snprintf(entry->user, sizeof(entry->user), "%s", TEST_USER);
	(void)snprintf(entry->password, sizeof(entry->password), "%s", TEST_PASSWORD);
	entry->width = 640U;
	entry->height = 480U;
}

/* Waits until the worker ends the tab or (when wait_connected) completes logon. */
static int
wait_tab_done_or_connected(
	struct rdp_tab *tab,
	struct test_server *srv,
	int wait_connected,
	int timeout_ms)
{
	uint64_t deadline;
	uint64_t now;
	struct timespec ts;
	int ended;
	int conn;

	/* Polls under condition variable until the target state or timeout arrives. */
	deadline = kl_clock_us() + (uint64_t)timeout_ms * 1000ULL;
	for (;;) {
		kl_mutex_lock(&tab->lock);
		ended = tab->ended;
		kl_mutex_unlock(&tab->lock);
		conn = atomic_load(&srv->connected);
		if (ended != 0)
			return 1;

		/* Connected is enough for a caller that asked so. */
		if (wait_connected != 0 && conn != 0)
			return 1;

		/* Gives up at the deadline. */
		now = kl_clock_us();
		if (now >= deadline)
			return 0;

		/* The wake-up time 20 ms from now. */
		(void)clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 20000000L;
		if (ts.tv_nsec >= 1000000000L) {
			ts.tv_sec += 1;
			ts.tv_nsec -= 1000000000L;
		}

		/* Sleeps until a post or 20 ms pass. */
		pthread_mutex_lock(&post_mu);
		(void)pthread_cond_timedwait(&post_cv, &post_mu, &ts);
		pthread_mutex_unlock(&post_mu);
	}
}

/* Resets a scripted fake_io capture buffer. */
static void
fake_io_init(
	struct fake_io *fio)
{
	memset(fio, 0, sizeof(*fio));
}

/* Appends emitted terminal text to the fake_io capture buffer. */
static void
fake_io_say(
	void *user,
	const char *text)
{
	struct fake_io *fio;
	size_t len;

	/* Stores text up to the buffer limit. */
	fio = (struct fake_io *)user;
	len = strlen(text);
	if (fio->output_len + len >= sizeof(fio->output))
		len = sizeof(fio->output) - 1U - fio->output_len;

	/* Keeps the text. */
	memcpy(fio->output + fio->output_len, text, len);
	fio->output_len += len;
	fio->output[fio->output_len] = '\0';
}

/* Captures the last launch-screen status text. */
static void
fake_io_status(
	void *user,
	const char *text)
{
	struct fake_io *fio;

	/* Keeps the question and finds the scripted answer. */
	fio = (struct fake_io *)user;
	if (text == NULL)
		fio->last_status[0] = '\0';
	else
		(void)snprintf(fio->last_status, sizeof(fio->last_status), "%s", text);
}

/* Returns the next scripted answer to thread_rdp_certificate_run. */
static int
fake_io_ask(
	void *user,
	const char *prompt,
	unsigned kind,
	char *answer,
	size_t size)
{
	struct fake_io *fio;
	unsigned idx;
	int err;

	/* Verifies certificate prompts always use line mode. */
	check_cond(kind == SESSION_ASK_LINE, "ask uses SESSION_ASK_LINE");
	fio = (struct fake_io *)user;
	idx = fio->ask_calls;
	fio->ask_calls++;
	if (idx < 16U)
		(void)snprintf(fio->prompts[idx], sizeof(fio->prompts[idx]), "%s", prompt);

	/* No answer left is a cancel. */
	if (idx >= fio->answer_count)
		return ECANCELED;

	/* The scripted error, if any. */
	err = fio->answer_errors[idx];
	if (err != 0)
		return err;

	/* The answer, or an empty one. */
	if (fio->answers[idx] != NULL)
		(void)snprintf(answer, size, "%s", fio->answers[idx]);
	else
		answer[0] = '\0';

	/* Succeeded: scripted answer delivered. */
	return 0;
}

/* Creates a fresh isolated XDG_CONFIG_HOME folder for one prompt subtest. */
static void
setup_fresh_folder(
	char *folder_out,
	size_t folder_size)
{
	char xdg[MIKUTERM_PATH_MAX];
	int rc;

	/* Uses an increasing directory name so no file ever needs deletion. */
	test_folder_seq++;
	(void)snprintf(xdg, sizeof(xdg), "%s/xdg-%u", test_out_dir, test_folder_seq);
	assert(mkdir(xdg, 0700) == 0);
	assert(setenv("XDG_CONFIG_HOME", xdg, 1) == 0);
	rc = mikuterm_folder_init();
	assert(rc == 0);
	(void)snprintf(folder_out, folder_size, "%s", mikuterm_folder());
}

/* Writes a text file, creating parent directories under the test folder. */
static void
write_text_file(
	const char *path,
	const char *text)
{
	int rc;

	/* Writes it the way the program does. */
	rc = mikuterm_file_replace(path, text, strlen(text));
	assert(rc == 0);
}

/* Reads a file completely into a NUL-terminated heap buffer. */
static char *
read_text_file(
	const char *path,
	size_t *size_out)
{
	char *text;
	size_t size;
	int rc;

	/* Reads it the way the program does. */
	text = NULL;
	size = 0U;
	rc = mikuterm_file_read(path, MIKUTERM_HOSTS_MAX, &text, &size);
	assert(rc == 0);
	if (size_out != NULL)
		*size_out = size;

	/* The text read. */
	return text;
}

/* Tests rdp_thread_probe for all four trust verdicts and zero bytes sent over TLS. */
static void
test_probe_trusts(void)
{
	struct test_server srv;
	struct rdp_host_entry entry;
	enum rdp_tls_trust trust;
	char fp[RDP_KNOWN_FINGERPRINT];
	int rc;

	/* CA-signed leaf certificate without pin -> CA, 0 TLS bytes. */
	atomic_store(&test_use_ca, 1);
	server_start(&srv, SRV_SESSION, "leaf", 0U);
	make_entry(&entry, "localhost", srv.port);
	rc = rdp_thread_probe(&entry, "", 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == 0, "probe CA rc == 0");
	check_cond(trust == RDP_TLS_TRUST_CA, "probe CA trust == CA");
	check_cond(strcmp(fp, test_leaf_fp) == 0, "probe CA fingerprint matches");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "probe CA sent 0 bytes over TLS");

	/* CA-signed leaf certificate with different pin -> CA still wins, 0 TLS bytes. */
	server_start(&srv, SRV_SESSION, "leaf", 0U);
	make_entry(&entry, "localhost", srv.port);
	rc = rdp_thread_probe(&entry, test_other_fp, 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == 0, "probe CA-over-pin rc == 0");
	check_cond(trust == RDP_TLS_TRUST_CA, "probe CA-over-pin trust == CA");
	check_cond(strcmp(fp, test_leaf_fp) == 0, "probe CA-over-pin fingerprint matches");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "probe CA-over-pin sent 0 bytes over TLS");

	/* Self-signed certificate without pin -> UNKNOWN, 0 TLS bytes. */
	atomic_store(&test_use_ca, 0);
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == 0, "probe UNKNOWN rc == 0");
	check_cond(trust == RDP_TLS_TRUST_UNKNOWN, "probe UNKNOWN trust == UNKNOWN");
	check_cond(strcmp(fp, test_self_fp) == 0, "probe UNKNOWN fingerprint matches");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "probe UNKNOWN sent 0 bytes over TLS");

	/* Self-signed certificate with matching pin -> PIN, 0 TLS bytes. */
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, test_self_fp, 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == 0, "probe PIN rc == 0");
	check_cond(trust == RDP_TLS_TRUST_PIN, "probe PIN trust == PIN");
	check_cond(strcmp(fp, test_self_fp) == 0, "probe PIN fingerprint matches");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "probe PIN sent 0 bytes over TLS");

	/* Self-signed certificate with different pin -> CHANGED, 0 TLS bytes. */
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, test_other_fp, 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == 0, "probe CHANGED rc == 0");
	check_cond(trust == RDP_TLS_TRUST_CHANGED, "probe CHANGED trust == CHANGED");
	check_cond(strcmp(fp, test_self_fp) == 0, "probe CHANGED fingerprint matches");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "probe CHANGED sent 0 bytes over TLS");
}

/* Tests rdp_thread_probe error reporting for NLA, no-TLS, unresponsive, and closed peers. */
static void
test_probe_errors(void)
{
	struct test_server srv;
	struct rdp_host_entry entry;
	enum rdp_tls_trust trust;
	char fp[RDP_KNOWN_FINGERPRINT];
	uint16_t closed_port;
	int closed_fd;
	int rc;

	/* Probes without the test CA. */
	atomic_store(&test_use_ca, 0);

	/* Server asking for NLA (HYBRID_REQUIRED_BY_SERVER = 0x05) -> EOPNOTSUPP. */
	server_start(&srv, SRV_FAILURE, NULL, 0x05U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == EOPNOTSUPP, "probe NLA returns EOPNOTSUPP");

	/* Server refusing TLS (SSL_NOT_ALLOWED_BY_SERVER = 0x02) -> EPROTONOSUPPORT. */
	server_start(&srv, SRV_FAILURE, NULL, 0x02U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == EPROTONOSUPPORT, "probe SSL_NOT_ALLOWED returns EPROTONOSUPPORT");

	/* Server without certificate (SSL_CERT_NOT_ON_SERVER = 0x03) -> EPROTONOSUPPORT. */
	server_start(&srv, SRV_FAILURE, NULL, 0x03U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == EPROTONOSUPPORT, "probe NO_CERT returns EPROTONOSUPPORT");

	/* Server returning X.224 CC without negotiation payload -> EPROTONOSUPPORT. */
	server_start(&srv, SRV_NO_NEG, NULL, 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == EPROTONOSUPPORT, "probe NO_NEG returns EPROTONOSUPPORT");

	/* Server choosing classic RDP without TLS -> EPROTONOSUPPORT. */
	server_start(&srv, SRV_RDP_ONLY, NULL, 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == EPROTONOSUPPORT, "probe RDP_ONLY returns EPROTONOSUPPORT");

	/* Server sending non-TLS bytes after selecting SSL -> EPROTO. */
	server_start(&srv, SRV_GARBAGE_TLS, NULL, 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 5U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == EPROTO, "probe GARBAGE_TLS returns EPROTO");

	/* Unresponsive server silent after TCP connect -> ETIMEDOUT. */
	server_start(&srv, SRV_SILENT_X224, NULL, 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 2U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == ETIMEDOUT, "probe SILENT_X224 returns ETIMEDOUT");

	/* Unresponsive server silent after X.224 CC SSL -> ETIMEDOUT. */
	server_start(&srv, SRV_SILENT_TLS, NULL, 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = rdp_thread_probe(&entry, "", 2U, &trust, fp, sizeof(fp));
	server_stop(&srv);
	check_cond(rc == ETIMEDOUT, "probe SILENT_TLS returns ETIMEDOUT");

	/* Closed loopback port -> ECONNREFUSED. */
	closed_fd = listen_loopback(&closed_port);
	close(closed_fd);
	make_entry(&entry, "127.0.0.1", closed_port);
	rc = rdp_thread_probe(&entry, "", 2U, &trust, fp, sizeof(fp));
	check_cond(rc == ECONNREFUSED, "probe closed port returns ECONNREFUSED");

	/* Invalid arguments -> EINVAL. */
	rc = rdp_thread_probe(NULL, "", 2U, &trust, fp, sizeof(fp));
	check_cond(rc == EINVAL, "probe NULL target returns EINVAL");
	rc = rdp_thread_probe(&entry, "", 2U, &trust, fp, 16U);
	check_cond(rc == EINVAL, "probe small fingerprint buffer returns EINVAL");
}

/* Tests worker verification in PIN mode (rejecting wrong/unknown pins with 0 TLS bytes) and NONE mode. */
static void
test_worker_pin_and_none(void)
{
	struct test_server srv;
	struct rdp_host_entry entry;
	struct rdp_tab *tab;
	char status[256];
	int rc;
	int done;

	/* PIN mode with wrong pin -> rejected, 0 bytes over TLS, exact error message. */
	atomic_store(&test_use_ca, 0);
	atomic_store(&test_judge_calls, 0);
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	tab = NULL;
	assert(rdp_tab_create("127.0.0.1", 640U, 480U, 1, (struct kl_app *)1, 1U, &tab) == 0);
	rc = rdp_thread_start(tab, &entry, &dummy_decoder_ops, 5U,
			      RDP_THREAD_VERIFY_PIN, test_other_fp);
	check_cond(rc == 0, "worker wrong-pin start == 0");
	done = wait_tab_done_or_connected(tab, &srv, 0, 5000);
	check_cond(done == 1, "worker wrong-pin ended promptly");
	kl_mutex_lock(&tab->lock);
	(void)snprintf(status, sizeof(status), "%s", tab->status_text);
	kl_mutex_unlock(&tab->lock);
	tab->connection.ops->close(&tab->connection);
	server_stop(&srv);
	check_cond(strcmp(status, "The computer's certificate is not the one accepted.") == 0,
		   "worker wrong-pin status text matches");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "worker wrong-pin sent 0 bytes over TLS");
	check_cond(atomic_load(&srv.auth_seen) == 0, "worker wrong-pin sent no credentials");
	check_cond(atomic_load(&test_judge_calls) == 1, "worker wrong-pin called judge once");

	/* PIN mode with empty pin (UNKNOWN) -> rejected, 0 bytes over TLS. */
	atomic_store(&test_use_ca, 0);
	atomic_store(&test_judge_calls, 0);
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	tab = NULL;
	assert(rdp_tab_create("127.0.0.1", 640U, 480U, 1, (struct kl_app *)1, 2U, &tab) == 0);
	rc = rdp_thread_start(tab, &entry, &dummy_decoder_ops, 5U,
			      RDP_THREAD_VERIFY_PIN, "");
	check_cond(rc == 0, "worker UNKNOWN start == 0");
	done = wait_tab_done_or_connected(tab, &srv, 0, 5000);
	check_cond(done == 1, "worker UNKNOWN ended promptly");
	kl_mutex_lock(&tab->lock);
	(void)snprintf(status, sizeof(status), "%s", tab->status_text);
	kl_mutex_unlock(&tab->lock);
	tab->connection.ops->close(&tab->connection);
	server_stop(&srv);
	check_cond(strcmp(status, "The computer's certificate is not the one accepted.") == 0,
		   "worker UNKNOWN status text matches");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "worker UNKNOWN sent 0 bytes over TLS");
	check_cond(atomic_load(&srv.auth_seen) == 0, "worker UNKNOWN sent no credentials");
	check_cond(atomic_load(&test_judge_calls) == 1, "worker UNKNOWN called judge once");

	/* PIN mode with matching pin -> connects over TLS. */
	atomic_store(&test_use_ca, 0);
	atomic_store(&test_judge_calls, 0);
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	tab = NULL;
	assert(rdp_tab_create("127.0.0.1", 640U, 480U, 1, (struct kl_app *)1, 3U, &tab) == 0);
	rc = rdp_thread_start(tab, &entry, &dummy_decoder_ops, 5U,
			      RDP_THREAD_VERIFY_PIN, test_self_fp);
	check_cond(rc == 0, "worker matching-pin start == 0");
	done = wait_tab_done_or_connected(tab, &srv, 1, 5000);
	check_cond(done == 1 && atomic_load(&srv.connected) == 1, "worker matching-pin connected");
	tab->connection.ops->close(&tab->connection);
	server_stop(&srv);
	check_cond(atomic_load(&srv.tls_bytes) > 0U, "worker matching-pin sent RDP over TLS");
	check_cond(atomic_load(&test_judge_calls) == 1, "worker matching-pin called judge once");

	/* PIN mode with CA-verified certificate and stale pin -> connects because CA wins. */
	atomic_store(&test_use_ca, 1);
	atomic_store(&test_judge_calls, 0);
	server_start(&srv, SRV_SESSION, "leaf", 0U);
	make_entry(&entry, "localhost", srv.port);
	tab = NULL;
	assert(rdp_tab_create("localhost", 640U, 480U, 1, (struct kl_app *)1, 4U, &tab) == 0);
	rc = rdp_thread_start(tab, &entry, &dummy_decoder_ops, 5U,
			      RDP_THREAD_VERIFY_PIN, test_other_fp);
	check_cond(rc == 0, "worker CA-rotated start == 0");
	done = wait_tab_done_or_connected(tab, &srv, 1, 5000);
	check_cond(done == 1 && atomic_load(&srv.connected) == 1, "worker CA-rotated connected");
	tab->connection.ops->close(&tab->connection);
	server_stop(&srv);
	check_cond(atomic_load(&test_judge_calls) == 1, "worker CA-rotated called judge once");

	/* NONE mode (network display) -> connects to self-signed server without calling rdp_tls_judge. */
	atomic_store(&test_use_ca, 0);
	atomic_store(&test_judge_calls, 0);
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	tab = NULL;
	assert(rdp_tab_create("127.0.0.1", 640U, 480U, 1, (struct kl_app *)1, 5U, &tab) == 0);
	rdp_tab_set_target_mode(tab, 1);
	rc = rdp_thread_start(tab, &entry, &dummy_decoder_ops, 5U,
			      RDP_THREAD_VERIFY_NONE, NULL);
	check_cond(rc == 0, "worker NONE start == 0");
	done = wait_tab_done_or_connected(tab, &srv, 1, 5000);
	check_cond(done == 1 && atomic_load(&srv.connected) == 1, "worker NONE connected");
	tab->connection.ops->close(&tab->connection);
	server_stop(&srv);
	check_cond(atomic_load(&test_judge_calls) == 0, "worker NONE did not call rdp_tls_judge");
}

/* Tests thread_rdp_certificate_run prompts, answers, file persistence, CHANGED, and read errors. */
static void
test_prompt_and_known_hosts(void)
{
	struct test_server srv;
	struct rdp_host_entry entry;
	struct fake_io fio;
	struct thread_rdp_cert_io io;
	char folder[MIKUTERM_PATH_MAX];
	char kh_path[MIKUTERM_PATH_MAX];
	char rdp_dir[MIKUTERM_PATH_MAX];
	char pin[RDP_KNOWN_FINGERPRINT];
	char grouped_self[THREAD_RDP_FP_GROUPED_MAX];
	char wrong_fp[RDP_KNOWN_FINGERPRINT];
	char expect[512];
	char seed[1024];
	char *saved;
	char *big;
	size_t saved_size;
	int rc;
	uid_t uid;

	/* A fingerprint shown in groups, and a wrong one. */
	thread_rdp_format_fingerprint(test_self_fp, grouped_self, sizeof(grouped_self));
	memcpy(wrong_fp, test_self_fp, sizeof(wrong_fp));
	wrong_fp[0] = (wrong_fp[0] == 'a') ? 'b' : 'a';

	/* The scripted user. */
	io.say = fake_io_say;
	io.status = fake_io_status;
	io.ask = fake_io_ask;
	io.user = &fio;

	/* 1. UNKNOWN + "no" and empty "" -> refuses without creating rdp/known_hosts. */
	atomic_store(&test_use_ca, 0);
	setup_fresh_folder(folder, sizeof(folder));
	assert(mikuterm_path(kh_path, sizeof(kh_path), "rdp/known_hosts") == 0);
	fake_io_init(&fio);
	fio.answers[0] = "no";
	fio.answer_count = 1U;
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EAGAIN, "prompt UNKNOWN no -> EAGAIN");
	check_cond(fio.ask_calls == 1U, "prompt UNKNOWN no asked once");
	(void)snprintf(expect, sizeof(expect),
		       "The authenticity of computer '127.0.0.1:%u' can't be established.",
		       (unsigned)srv.port);
	check_cond(strstr(fio.output, expect) != NULL, "prompt UNKNOWN shows computer address");
	(void)snprintf(expect, sizeof(expect),
		       "Certificate fingerprint is SHA256 %s.", grouped_self);
	check_cond(strstr(fio.output, expect) != NULL, "prompt UNKNOWN shows grouped SHA256");
	check_cond(strcmp(fio.prompts[0],
			  "Are you sure you want to continue connecting (yes/no/[fingerprint])? ") == 0,
		   "prompt UNKNOWN question matches ssh form");
	check_cond(mikuterm_file_exists(kh_path) == 0, "prompt UNKNOWN no wrote no file");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "prompt UNKNOWN no sent 0 TLS bytes");

	/* Empty answer also declines. */
	fake_io_init(&fio);
	fio.answers[0] = "   ";
	fio.answer_count = 1U;
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EAGAIN, "prompt UNKNOWN empty -> EAGAIN");
	check_cond(mikuterm_file_exists(kh_path) == 0, "prompt UNKNOWN empty wrote no file");

	/* EPIPE propagates cleanly. */
	fake_io_init(&fio);
	fio.answer_errors[0] = EPIPE;
	fio.answer_count = 1U;
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EPIPE, "prompt UNKNOWN EPIPE propagates");

	/* 2. UNKNOWN + "yes" -> creates rdp/ and saves rdp/known_hosts, then second probe is PIN without asking. */
	setup_fresh_folder(folder, sizeof(folder));
	assert(mikuterm_path(kh_path, sizeof(kh_path), "rdp/known_hosts") == 0);
	fake_io_init(&fio);
	fio.answers[0] = "YES";
	fio.answer_count = 1U;
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == 0, "prompt UNKNOWN yes -> 0");
	check_cond(strcmp(pin, test_self_fp) == 0, "prompt UNKNOWN yes outputs pin");
	check_cond(mikuterm_file_exists(kh_path) == 1, "prompt UNKNOWN yes created rdp/known_hosts");
	saved = read_text_file(kh_path, &saved_size);
	(void)snprintf(expect, sizeof(expect), "127.0.0.1:%u sha256:%s\n",
		       (unsigned)srv.port, test_self_fp);
	check_cond(strcmp(saved, expect) == 0, "prompt UNKNOWN yes wrote exact known_hosts line");
	free(saved);

	/* Re-run against the same port now already in rdp/known_hosts -> PIN, no prompt. */
	fake_io_init(&fio);
	server_start(&srv, SRV_SESSION, "self", 0U);
	(void)snprintf(seed, sizeof(seed), "127.0.0.1:%u sha256:%s\n",
		       (unsigned)srv.port, test_self_fp);
	write_text_file(kh_path, seed);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == 0, "prompt PIN -> 0");
	check_cond(fio.ask_calls == 0U, "prompt PIN did not ask");
	check_cond(strcmp(pin, test_self_fp) == 0, "prompt PIN outputs pin");

	/* 3. UNKNOWN + wrong fingerprint re-asks, then accepts grouped fingerprint and preserves broken/comment lines. */
	setup_fresh_folder(folder, sizeof(folder));
	assert(mikuterm_path(kh_path, sizeof(kh_path), "rdp/known_hosts") == 0);
	(void)snprintf(seed, sizeof(seed),
		       "# user comment stays\n"
		       "not a valid known hosts line at all\n"
		       "desk.example:3389 sha256:%s\n",
		       test_other_fp);
	write_text_file(kh_path, seed);
	fake_io_init(&fio);
	fio.answers[0] = "maybe";
	fio.answers[1] = wrong_fp;
	fio.answers[2] = grouped_self;
	fio.answer_count = 3U;
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == 0, "prompt retry + grouped fingerprint -> 0");
	check_cond(fio.ask_calls == 3U, "prompt retried twice before accepting fingerprint");
	check_cond(strcmp(fio.prompts[1], "Please type 'yes', 'no' or the fingerprint: ") == 0,
		   "prompt retry wording matches");
	check_cond(strcmp(pin, test_self_fp) == 0, "prompt fingerprint outputs pin");
	saved = read_text_file(kh_path, &saved_size);
	check_cond(strstr(saved, "# user comment stays\n") != NULL, "comment line preserved");
	check_cond(strstr(saved, "not a valid known hosts line at all\n") != NULL, "broken line preserved");
	(void)snprintf(expect, sizeof(expect), "desk.example:3389 sha256:%s\n", test_other_fp);
	check_cond(strstr(saved, expect) != NULL, "other host line preserved");
	(void)snprintf(expect, sizeof(expect), "127.0.0.1:%u sha256:%s\n",
		       (unsigned)srv.port, test_self_fp);
	check_cond(strstr(saved, expect) != NULL, "accepted host line appended");
	free(saved);

	/* Also verify lowercase compact fingerprint and SHA256-prefixed fingerprint match. */
	check_cond(thread_rdp_confirm(test_self_fp, test_self_fp) == THREAD_CONFIRM_YES,
		   "confirm accepts compact lowercase fingerprint");
	(void)snprintf(expect, sizeof(expect), "  SHA256 %s  ", grouped_self);
	check_cond(thread_rdp_confirm(expect, test_self_fp) == THREAD_CONFIRM_YES,
		   "confirm accepts SHA256-prefixed grouped fingerprint");
	(void)snprintf(expect, sizeof(expect), "sha256:%s", test_self_fp);
	check_cond(thread_rdp_confirm(expect, test_self_fp) == THREAD_CONFIRM_YES,
		   "confirm accepts sha256: prefix");
	check_cond(thread_rdp_confirm(wrong_fp, test_self_fp) == THREAD_CONFIRM_AGAIN,
		   "confirm rejects wrong fingerprint");

	/* 4. CA trust -> no prompt, returns observed fingerprint as pin. */
	atomic_store(&test_use_ca, 1);
	setup_fresh_folder(folder, sizeof(folder));
	fake_io_init(&fio);
	server_start(&srv, SRV_SESSION, "leaf", 0U);
	make_entry(&entry, "localhost", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == 0, "prompt CA -> 0");
	check_cond(fio.ask_calls == 0U, "prompt CA did not ask");
	check_cond(strcmp(pin, test_leaf_fp) == 0, "prompt CA outputs leaf fingerprint as pin");
	atomic_store(&test_use_ca, 0);

	/* 5. CHANGED -> warns with frame + line number, waits for Enter, accepts no answer, does NOT modify file, returns EAGAIN. */
	setup_fresh_folder(folder, sizeof(folder));
	assert(mikuterm_path(kh_path, sizeof(kh_path), "rdp/known_hosts") == 0);
	server_start(&srv, SRV_SESSION, "self", 0U);
	(void)snprintf(seed, sizeof(seed),
		       "# header\n"
		       "corrupted line\n"
		       "127.0.0.1:%u sha256:%s\n"
		       "other.example:3389 sha256:%s\n",
		       (unsigned)srv.port, test_other_fp, test_other_fp);
	write_text_file(kh_path, seed);
	fake_io_init(&fio);
	fio.answers[0] = "yes";
	fio.answer_count = 1U;
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EAGAIN, "prompt CHANGED -> EAGAIN");
	check_cond(pin[0] == '\0', "prompt CHANGED yes gives no pin");
	check_cond(fio.ask_calls == 1U, "prompt CHANGED waits once");
	check_cond(strcmp(fio.prompts[0], "Press Enter to go back. ") == 0,
		   "prompt CHANGED waits for Enter only");
	check_cond(strstr(fio.output, "WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!") != NULL,
		   "prompt CHANGED shows warning frame");
	check_cond(strstr(fio.output, grouped_self) != NULL,
		   "prompt CHANGED shows current fingerprint");
	check_cond(strstr(fio.output, "Remove line 3 of rdp/known_hosts to accept the new certificate.") != NULL,
		   "prompt CHANGED shows line number and shown path");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "prompt CHANGED sent 0 TLS bytes");
	saved = read_text_file(kh_path, &saved_size);
	check_cond(strcmp(saved, seed) == 0, "prompt CHANGED left known_hosts unchanged");
	free(saved);

	/* A tab closed while the warning waits ends the launch. */
	fake_io_init(&fio);
	fio.answer_errors[0] = EPIPE;
	fio.answer_count = 1U;
	server_start(&srv, SRV_SESSION, "self", 0U);
	(void)snprintf(seed, sizeof(seed), "127.0.0.1:%u sha256:%s\n",
		       (unsigned)srv.port, test_other_fp);
	write_text_file(kh_path, seed);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EPIPE, "prompt CHANGED EPIPE propagates");
	check_cond(atomic_load(&srv.tls_bytes) == 0U, "prompt CHANGED EPIPE sent 0 TLS bytes");

	/* 6. Unreadable rdp/known_hosts (directory -> EIO, and oversized -> EFBIG) -> refuses without probing or asking. */
	setup_fresh_folder(folder, sizeof(folder));
	assert(mikuterm_path(rdp_dir, sizeof(rdp_dir), "rdp") == 0);
	assert(mikuterm_path(kh_path, sizeof(kh_path), "rdp/known_hosts") == 0);
	assert(mkdir(folder, 0700) == 0 || errno == EEXIST);
	assert(mkdir(rdp_dir, 0700) == 0);
	assert(mkdir(kh_path, 0700) == 0);
	fake_io_init(&fio);
	fio.answers[0] = "yes";
	fio.answer_count = 1U;
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EAGAIN, "unreadable known_hosts (dir) -> EAGAIN");
	check_cond(fio.ask_calls == 0U, "unreadable known_hosts (dir) did not ask");
	check_cond(atomic_load(&srv.accepted) == 0, "unreadable known_hosts (dir) did not connect");
	check_cond(strstr(fio.output, "Could not read rdp/known_hosts") != NULL,
		   "unreadable known_hosts (dir) reported read error");

	/* Oversized rdp/known_hosts (> MIKUTERM_HOSTS_MAX) -> refuses without connecting. */
	setup_fresh_folder(folder, sizeof(folder));
	assert(mikuterm_path(kh_path, sizeof(kh_path), "rdp/known_hosts") == 0);
	big = (char *)malloc(MIKUTERM_HOSTS_MAX + 64U);
	assert(big != NULL);
	memset(big, '#', MIKUTERM_HOSTS_MAX + 64U);
	assert(mikuterm_file_replace(kh_path, big, MIKUTERM_HOSTS_MAX + 64U) == 0);
	free(big);
	fake_io_init(&fio);
	fio.answers[0] = "yes";
	fio.answer_count = 1U;
	server_start(&srv, SRV_SESSION, "self", 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EAGAIN, "oversized known_hosts -> EAGAIN");
	check_cond(fio.ask_calls == 0U, "oversized known_hosts did not ask");
	check_cond(atomic_load(&srv.accepted) == 0, "oversized known_hosts did not connect");

	/* 7. Unwritable rdp/ directory after accepting UNKNOWN -> warns and still connects once. */
	uid = geteuid();
	if (uid != 0) {
		setup_fresh_folder(folder, sizeof(folder));
		assert(mikuterm_path(rdp_dir, sizeof(rdp_dir), "rdp") == 0);
		assert(mkdir(folder, 0700) == 0 || errno == EEXIST);
		assert(mkdir(rdp_dir, 0500) == 0);
		fake_io_init(&fio);
		fio.answers[0] = "yes";
		fio.answer_count = 1U;
		server_start(&srv, SRV_SESSION, "self", 0U);
		make_entry(&entry, "127.0.0.1", srv.port);
		rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
		server_stop(&srv);
		(void)chmod(rdp_dir, 0700);
		check_cond(rc == 0, "unwritable known_hosts still connects once");
		check_cond(strcmp(pin, test_self_fp) == 0, "unwritable known_hosts still pins fingerprint");
		check_cond(strstr(fio.output, "Failed to add the computer to the list of known hosts (rdp/known_hosts).") != NULL,
			   "unwritable known_hosts emitted warning");
	}

	/* 8. NLA and no-TLS probe errors produce expected user messages. */
	setup_fresh_folder(folder, sizeof(folder));
	fake_io_init(&fio);
	server_start(&srv, SRV_FAILURE, NULL, 0x05U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EAGAIN, "prompt NLA -> EAGAIN");
	check_cond(fio.ask_calls == 0U, "prompt NLA did not ask");
	check_cond(strstr(fio.output,
			  "The computer asks for network level authentication, which is not supported yet.") != NULL,
		   "prompt NLA exact message shown");

	/* A server without negotiation. */
	fake_io_init(&fio);
	server_start(&srv, SRV_NO_NEG, NULL, 0U);
	make_entry(&entry, "127.0.0.1", srv.port);
	rc = thread_rdp_certificate_run(&entry, 5U, &io, pin, sizeof(pin));
	server_stop(&srv);
	check_cond(rc == EAGAIN, "prompt no-TLS -> EAGAIN");
	check_cond(fio.ask_calls == 0U, "prompt no-TLS did not ask");
	check_cond(strstr(fio.output, "The computer does not support TLS.") != NULL,
		   "prompt no-TLS message shown");
}
