/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for Display Sink UDP discovery and offer reception in
 * userland/desktop/dispsink/main.c against libkeiland's real socket and
 * thread layers, netdisp-proto.c, and libcrypto.
 *
 * Verifies:
 *   1. Binding UDP 127.0.0.1:33890 (FAIL with explicit reason if in use).
 *   2. DISPSINK_ADV_HOST=127.0.0.1 delivers valid decoded ADV packets.
 *   3. adv_stop completes within 200 ms.
 *   4. adv_stop completes within 200 ms under a burst and continuous flood
 *      of 200+ malformed datagrams.
 *   5. Valid encrypted OFFER reception formats sender IP without a port,
 *      posts DISPSINK_POST_OFFER, omits peer username from DISPSINK_LOG
 *      output, and tears down cleanly through adv_stop.
 *   6. Unparseable DISPSINK_ADV_HOST values are skipped safely.
 */

#define main dispsink_app_main
#include "userland/desktop/dispsink/main.c"
#undef main

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Maximum stop latency allowed by the discovery teardown contract. */
#define TEST_STOP_LIMIT_MS	200ULL

/* Number of malformed datagrams required for flood stop verification. */
#define TEST_FLOOD_COUNT	200U

/*
 * State shared between the test driver and the malformed-datagram flooder
 * thread during continuous-flood teardown testing.
 */
struct flood_ctx {
	uint16_t port;
	atomic_int stop;
	atomic_uint sent;
};

/* Counts checks executed and failures recorded by this test binary. */
static unsigned test_checks;
static unsigned test_failures;

/* Records posts emitted by adv_thread_main through stubbed kl_app_post. */
static struct kl_mutex stub_post_lock;
static struct kl_cond stub_post_cond;
static unsigned stub_post_count;
static uint32_t stub_last_post_code;

static void check(const char *label, int condition);
static int open_discovery_listener(struct kl_socket **out_sock);
static void drain_listener(struct kl_socket *listener);
static int recv_adv_within(struct kl_socket *listener, unsigned timeout_ms, struct netdisp_adv *out_adv);
static void init_adv_state(struct dispsink_adv_state *st, const char *name);
static void flood_thread_main(void *arg);
static int test_adv_delivery_and_stop(struct kl_socket *listener);
static int test_flood_stop(struct kl_socket *listener);
static int test_offer_and_logging(struct kl_socket *listener, const char *out_dir);
static int test_invalid_adv_host(void);

/*
 * Stubs for UI, RDP, and identity symbols referenced only by dispsink_app_main.
 */
int
dispsink_identity(
	uint8_t id[NETDISP_DEVICE_ID_LEN])
{
	/* Fills a deterministic test ID if called. */
	memset(id, 0x11, NETDISP_DEVICE_ID_LEN);
	return 0;
}

int
kl_app_post(
	struct kl_app *app,
	uint32_t code,
	void *data)
{
	(void)app;
	(void)data;

	/* Records the posted code and wakes any waiting test thread. */
	kl_mutex_lock(&stub_post_lock);

	stub_last_post_code = code;
	stub_post_count++;
	kl_cond_broadcast(&stub_post_cond);

	kl_mutex_unlock(&stub_post_lock);

	/* Succeeded: recorded the application post. */
	return 0;
}

struct kl_app *kl_app_open(const struct kl_app_options *o) { (void)o; return NULL; }
void kl_app_close(struct kl_app *a) { (void)a; }
struct kl_window *kl_app_window_create(struct kl_app *a, const struct kl_window_options *o) { (void)a; (void)o; return NULL; }
void kl_window_close(struct kl_window *w) { (void)w; }
int kl_window_present(struct kl_window *w, const uint32_t *p, size_t s) { (void)w; (void)p; (void)s; return 0; }
int kl_window_present_resize(struct kl_window *w, uint32_t *rw, uint32_t *rh) { (void)w; (void)rw; (void)rh; return -1; }
void kl_window_set_cursor_hidden(struct kl_window *w, int h) { (void)w; (void)h; }
void kl_window_set_fullscreen(struct kl_window *w, int f) { (void)w; (void)f; }
int kl_window_fullscreen(const struct kl_window *w) { (void)w; return 0; }
int kl_app_dispatch(struct kl_app *a, int t) { (void)a; (void)t; return -1; }
int kl_app_take(struct kl_app *a, struct kl_app_event *e) { (void)a; (void)e; return 0; }
int kl_canvas_init(struct kl_canvas *c, uint32_t *p, size_t s, int w, int h) { (void)c; (void)p; (void)s; (void)w; (void)h; return -1; }
void kl_canvas_release(struct kl_canvas *c) { (void)c; }
void kl_canvas_fill(struct kl_canvas *c, const struct kl_rect *r, uint32_t col) { (void)c; (void)r; (void)col; }
void kl_canvas_round(struct kl_canvas *c, float x, float y, float w, float h, float r, uint32_t col) { (void)c; (void)x; (void)y; (void)w; (void)h; (void)r; (void)col; }
void kl_canvas_round_border(struct kl_canvas *c, float x, float y, float w, float h, float r, float t, uint32_t col) { (void)c; (void)x; (void)y; (void)w; (void)h; (void)r; (void)t; (void)col; }
int kl_text_open(struct kl_text *t, const char *p, const char *f) { (void)t; (void)p; (void)f; return -1; }
void kl_text_close(struct kl_text *t) { (void)t; }
int kl_text_draw_fit(struct kl_text *t, struct kl_canvas *c, int x, int y, const char *s, unsigned px, int b, int mw, uint32_t col) { (void)t; (void)c; (void)x; (void)y; (void)s; (void)px; (void)b; (void)mw; (void)col; return 0; }
int rdp_evdev_to_scancode(uint32_t e, uint16_t *s, uint16_t *f) { (void)e; (void)s; (void)f; return 0; }
int rdp_app_session_start(struct kl_app *a, struct kl_window *w, const struct rdp_app_target *t, struct rdp_app_session **o) { (void)a; (void)w; (void)t; (void)o; return -1; }
void rdp_app_session_stop(struct rdp_app_session *s) { (void)s; }
void rdp_app_session_send_key(struct rdp_app_session *s, uint16_t sc, uint16_t fl) { (void)s; (void)sc; (void)fl; }
void rdp_app_session_send_mouse(struct rdp_app_session *s, uint16_t fl, uint16_t x, uint16_t y) { (void)s; (void)fl; (void)x; (void)y; }
void rdp_app_session_request_resize(struct rdp_app_session *s, uint32_t w, uint32_t h) { (void)s; (void)w; (void)h; }
int rdp_app_session_copy_frame(struct rdp_app_session *s, uint32_t *p, uint32_t w, uint32_t h) { (void)s; (void)p; (void)w; (void)h; return 0; }
int rdp_app_session_frame_size(struct rdp_app_session *s, uint32_t *w, uint32_t *h) { (void)s; (void)w; (void)h; return 0; }

/*
 * Runs all Display Sink discovery and offer host tests.
 */
int
main(
	int argc,
	char **argv)
{
	struct kl_socket *listener;
	const char *out_dir;
	int error;

	/* Requires an output directory for stderr log capture. */
	if (argc != 2 || argv[1][0] != '/') {
		fprintf(stderr, "usage: dispsink-advert-host-test OUT_DIR\n");
		return 2;
	}

	out_dir = argv[1];

	/* Initializes the post synchronization primitives. */
	if (kl_mutex_init(&stub_post_lock) != 0 || kl_cond_init(&stub_post_cond) != 0) {
		fprintf(stderr, "dispsink-advert-host-test: FAIL (sync init failed)\n");
		return 1;
	}

	/* Binds UDP 127.0.0.1:33890; port in use is a hard FAIL, never a skip. */
	listener = NULL;
	error = open_discovery_listener(&listener);
	if (error != 0) {
		printf("FAIL: cannot bind UDP 127.0.0.1:%u (%s, errno=%d)\n",
		       (unsigned)NETDISP_DISCOVERY_PORT,
		       strerror(error),
		       error);
		printf("dispsink-advert-host-test: FAIL (port %u unavailable)\n",
		       (unsigned)NETDISP_DISCOVERY_PORT);
		kl_cond_destroy(&stub_post_cond);
		kl_mutex_destroy(&stub_post_lock);
		return 1;
	}

	/* Executes all discovery, stop-latency, flood, offer, and logging tests. */
	(void)test_adv_delivery_and_stop(listener);
	(void)test_flood_stop(listener);
	(void)test_offer_and_logging(listener, out_dir);
	(void)test_invalid_adv_host();

	/* Releases the discovery listener and synchronization primitives. */
	kl_socket_close(listener);
	kl_cond_destroy(&stub_post_cond);
	kl_mutex_destroy(&stub_post_lock);

	/* Reports summary counts and final PASS/FAIL line. */
	printf("dispsink-advert-host-test: %u checks, %u failures\n",
	       test_checks,
	       test_failures);
	if (test_failures != 0U) {
		printf("dispsink-advert-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("dispsink-advert-host-test: PASS\n");
	return 0;
}

/* Records one test assertion outcome. */
static void
check(
	const char *label,
	int condition)
{
	/* Counts every check and logs failures immediately. */
	test_checks++;
	if (!condition) {
		test_failures++;
		printf("FAIL: %s\n", label);
	}
}

/* Opens a nonblocking IPv4 UDP listener on 127.0.0.1:33890. */
static int
open_discovery_listener(
	struct kl_socket **out_sock)
{
	struct kl_socket *sock;
	struct kl_address addr;
	int error;

	/* Opens the listener UDP socket. */
	sock = NULL;
	error = kl_socket_open(KL_ADDRESS_IPV4,
			       KL_SOCKET_DATAGRAM,
			       KL_SOCKET_NONBLOCKING,
			       &sock);
	if (error != 0)
		return error;

	/* Binds to 127.0.0.1:NETDISP_DISCOVERY_PORT without skipping EADDRINUSE. */
	kl_address_loopback(KL_ADDRESS_IPV4,
			    (uint16_t)NETDISP_DISCOVERY_PORT,
			    &addr);
	error = kl_socket_bind(sock, &addr);
	if (error != 0) {
		kl_socket_close(sock);
		return error;
	}

	/* Succeeded: returns the bound discovery listener. */
	*out_sock = sock;
	return 0;
}

/* Discards any queued UDP datagrams left over from a previous test case. */
static void
drain_listener(
	struct kl_socket *listener)
{
	uint8_t buf[NETDISP_ADV_MAX_LEN + 64U];
	size_t rx_len;
	int error;

	/* Drains until the nonblocking listener socket reports EAGAIN. */
	for (;;) {
		rx_len = 0U;
		error = kl_socket_receive_from(listener, buf, sizeof(buf), NULL, &rx_len);
		if (error != 0)
			break;
	}
}

/* Waits up to timeout_ms for a valid ADV packet on listener. */
static int
recv_adv_within(
	struct kl_socket *listener,
	unsigned timeout_ms,
	struct netdisp_adv *out_adv)
{
	struct kl_socket_wait wait;
	uint8_t buf[NETDISP_ADV_MAX_LEN + 64U];
	uint64_t deadline;
	uint64_t now;
	size_t ready;
	size_t rx_len;
	int remain;
	int decoded;
	int error;

	/* Polls until a decodable ADV packet arrives or timeout_ms elapses. */
	deadline = dispsink_now_ms() + (uint64_t)timeout_ms;
	for (;;) {
		now = dispsink_now_ms();
		if (now >= deadline)
			return ETIMEDOUT;

		remain = (int)(deadline - now);
		memset(&wait, 0, sizeof(wait));
		wait.socket = listener;
		wait.events = KL_SOCKET_READABLE;
		ready = 0U;
		error = kl_socket_poll(&wait, 1U, remain, &ready);
		if (error != 0)
			return error;

		if ((wait.ready & KL_SOCKET_READABLE) == 0U)
			continue;

		rx_len = 0U;
		error = kl_socket_receive_from(listener, buf, sizeof(buf), NULL, &rx_len);
		if (error != 0)
			continue;

		decoded = netdisp_adv_decode(buf, rx_len, out_adv);
		if (decoded == 0)
			return 0;
	}
}

/* Initializes a test advertiser state record with a deterministic device_id. */
static void
init_adv_state(
	struct dispsink_adv_state *st,
	const char *name)
{
	size_t i;

	/* Zeroes the state and sets fixed geometry and identity bytes. */
	memset(st, 0, sizeof(*st));
	for (i = 0U; i < NETDISP_DEVICE_ID_LEN; i++)
		st->device_id[i] = (uint8_t)(0x30U + i);

	(void)snprintf(st->device_name, sizeof(st->device_name), "%s", name);
	st->width = 1920U;
	st->height = 1080U;
}

/* Continuously transmits malformed UDP datagrams until asked to stop. */
static void
flood_thread_main(
	void *arg)
{
	struct flood_ctx *ctx;
	struct kl_socket *sender;
	struct kl_address dst;
	uint8_t junk[NETDISP_OFFER_MAX_LEN + 96U];
	size_t sent_len;
	size_t payload_len;
	unsigned count;
	int error;

	/* Opens a dedicated IPv4 datagram socket for flooding. */
	ctx = (struct flood_ctx *)arg;
	sender = NULL;
	error = kl_socket_open(KL_ADDRESS_IPV4, KL_SOCKET_DATAGRAM, 0U, &sender);
	if (error != 0)
		return;

	kl_address_loopback(KL_ADDRESS_IPV4, ctx->port, &dst);
	memset(junk, 0x5AU, sizeof(junk));

	/* Sends malformed datagrams of varying sizes while stop is zero. */
	count = 0U;
	while (atomic_load(&ctx->stop) == 0) {
		if ((count % 4U) == 0U) {
			payload_len = 0U;
		} else if ((count % 4U) == 1U) {
			payload_len = 16U;
		} else if ((count % 4U) == 2U) {
			payload_len = NETDISP_OFFER_MAX_LEN;
		} else {
			payload_len = sizeof(junk);
		}

		(void)kl_socket_send_to(sender, junk, payload_len, &dst, &sent_len);
		count++;
		atomic_store(&ctx->sent, count);
	}

	/* Releases the sender socket on exit. */
	kl_socket_close(sender);
}

/* Verifies ADV delivery via DISPSINK_ADV_HOST=127.0.0.1 and stop under 200 ms. */
static int
test_adv_delivery_and_stop(
	struct kl_socket *listener)
{
	struct dispsink_adv_state st;
	struct netdisp_adv adv;
	uint64_t t0;
	uint64_t elapsed;
	int error;

	/* Configures unicast advertisement delivery to loopback. */
	drain_listener(listener);
	(void)setenv("DISPSINK_ADV_HOST", "127.0.0.1", 1);
	(void)unsetenv("DISPSINK_LOG");
	init_adv_state(&st, "test-sink");
	error = kl_mutex_init(&st.lock);
	check("adv: mutex init succeeds", error == 0);
	if (error != 0)
		return error;

	/* Starts discovery and confirms handles and ephemeral port are active. */
	error = adv_start(&st);
	check("adv: adv_start returns 0", error == 0);
	check("adv: socket and waker opened", st.socket != NULL && st.waker != NULL);
	check("adv: ephemeral reply_port assigned", st.reply_port != 0U);

	/* Receives and validates the decoded ADV packet on UDP 33890. */
	memset(&adv, 0, sizeof(adv));
	error = recv_adv_within(listener, 2000U, &adv);
	check("adv: received ADV packet on 127.0.0.1:33890", error == 0);
	if (error == 0) {
		check("adv: device_id matches",
		      memcmp(adv.device_id, st.device_id, NETDISP_DEVICE_ID_LEN) == 0);
		check("adv: public key matches",
		      memcmp(adv.pk, st.pk, NETDISP_KEY_LEN) == 0);
		check("adv: nonce matches",
		      memcmp(adv.nonce, st.nonce, NETDISP_NONCE_LEN) == 0);
		check("adv: reply_port matches bound socket",
		      adv.reply_port == st.reply_port);
		check("adv: preferred geometry matches",
		      adv.pref_width == 1920U &&
		      adv.pref_height == 1080U &&
		      adv.pref_scale120 == 120U);
		check("adv: device name matches",
		      strcmp(adv.device_name, "test-sink") == 0);
	}

	/* Stops discovery and confirms teardown completes within 200 ms. */
	t0 = dispsink_now_ms();
	adv_stop(&st);
	elapsed = dispsink_now_ms() - t0;
	check("adv: adv_stop returns within 200 ms", elapsed <= TEST_STOP_LIMIT_MS);
	check("adv: adv_stop clears thread, socket, and waker",
	      st.thread == NULL && st.socket == NULL && st.waker == NULL);

	/* Calling adv_stop again must remain a safe no-op. */
	adv_stop(&st);
	check("adv: second adv_stop is idempotent",
	      st.thread == NULL && st.socket == NULL && st.waker == NULL);

	kl_mutex_destroy(&st.lock);
	return 0;
}

/* Verifies adv_stop finishes within 200 ms during a 200+ malformed datagram flood. */
static int
test_flood_stop(
	struct kl_socket *listener)
{
	struct dispsink_adv_state st;
	struct netdisp_adv adv;
	struct kl_socket *sender;
	struct kl_address dst;
	struct flood_ctx flood;
	struct kl_thread_options topts;
	struct kl_thread *flood_thread;
	uint8_t junk[NETDISP_OFFER_MAX_LEN + 96U];
	uint64_t t0;
	uint64_t elapsed;
	size_t sent_len;
	unsigned i;
	int error;

	/* Part A: bursts 200 malformed datagrams directly, then stops. */
	drain_listener(listener);
	(void)setenv("DISPSINK_ADV_HOST", "127.0.0.1", 1);
	(void)unsetenv("DISPSINK_LOG");
	init_adv_state(&st, "flood-burst");
	error = kl_mutex_init(&st.lock);
	check("flood-burst: mutex init succeeds", error == 0);
	if (error != 0)
		return error;

	error = adv_start(&st);
	check("flood-burst: adv_start returns 0", error == 0);
	error = recv_adv_within(listener, 2000U, &adv);
	check("flood-burst: received initial ADV", error == 0);

	sender = NULL;
	error = kl_socket_open(KL_ADDRESS_IPV4, KL_SOCKET_DATAGRAM, 0U, &sender);
	check("flood-burst: sender socket open", error == 0);
	if (error == 0) {
		kl_address_loopback(KL_ADDRESS_IPV4, st.reply_port, &dst);
		memset(junk, 0xA5, sizeof(junk));
		for (i = 0U; i < TEST_FLOOD_COUNT; i++) {
			(void)kl_socket_send_to(sender,
						junk,
						(i % 2U) == 0U ? 32U : sizeof(junk),
						&dst,
						&sent_len);
		}
		kl_socket_close(sender);
	}

	t0 = dispsink_now_ms();
	adv_stop(&st);
	elapsed = dispsink_now_ms() - t0;
	check("flood-burst: adv_stop returns within 200 ms after 200 bad datagrams",
	      elapsed <= TEST_STOP_LIMIT_MS);
	check("flood-burst: no offer accepted from malformed datagrams",
	      st.have_offer == 0);

	/* Part B: stops while a background thread continuously floods >200 bad datagrams. */
	drain_listener(listener);
	error = adv_start(&st);
	check("flood-cont: adv_start returns 0", error == 0);
	error = recv_adv_within(listener, 2000U, &adv);
	check("flood-cont: received initial ADV", error == 0);

	flood.port = st.reply_port;
	atomic_init(&flood.stop, 0);
	atomic_init(&flood.sent, 0U);
	memset(&topts, 0, sizeof(topts));
	topts.run = flood_thread_main;
	topts.argument = &flood;
	topts.name = "bad-flood";
	topts.priority = KL_THREAD_PRIORITY_NORMAL;
	flood_thread = NULL;
	error = kl_thread_start(&topts, &flood_thread);
	check("flood-cont: flood thread started", error == 0);

	/* Waits until at least 200 malformed datagrams have been transmitted. */
	t0 = dispsink_now_ms();
	while (atomic_load(&flood.sent) < TEST_FLOOD_COUNT &&
	       dispsink_now_ms() - t0 < 2000ULL)
		kl_thread_sleep(1U);

	check("flood-cont: at least 200 bad datagrams sent",
	      atomic_load(&flood.sent) >= TEST_FLOOD_COUNT);

	/* Calls adv_stop while the flooder is still actively sending datagrams. */
	t0 = dispsink_now_ms();
	adv_stop(&st);
	elapsed = dispsink_now_ms() - t0;
	check("flood-cont: adv_stop returns within 200 ms during active flood",
	      elapsed <= TEST_STOP_LIMIT_MS);
	check("flood-cont: handles cleared and no offer accepted",
	      st.thread == NULL && st.socket == NULL && st.waker == NULL && st.have_offer == 0);

	/* Stops and joins the flooder thread cleanly. */
	atomic_store(&flood.stop, 1);
	if (flood_thread != NULL)
		(void)kl_thread_join(flood_thread);

	kl_mutex_destroy(&st.lock);
	return 0;
}

/* Verifies encrypted OFFER handling, portless IPv4 formatting, and DISPSINK_LOG filtering. */
static int
test_offer_and_logging(
	struct kl_socket *listener,
	const char *out_dir)
{
	struct dispsink_adv_state st;
	struct netdisp_adv adv;
	struct netdisp_offer_plain plain;
	struct kl_socket *sender;
	struct kl_address dst;
	uint8_t pkt[NETDISP_OFFER_MAX_LEN];
	char log_path[512];
	char log_buf[1024];
	FILE *capture;
	FILE *reader;
	size_t pkt_len;
	size_t sent_len;
	size_t got;
	uint64_t t0;
	uint64_t elapsed;
	int saved_stderr;
	int posted;
	int error;

	/* Enables DISPSINK_LOG and redirects stderr to a capture file under out_dir. */
	drain_listener(listener);
	(void)setenv("DISPSINK_ADV_HOST", "127.0.0.1", 1);
	(void)setenv("DISPSINK_LOG", "1", 1);
	(void)snprintf(log_path, sizeof(log_path), "%s/dispsink-stderr.log", out_dir);
	capture = fopen(log_path, "wb");
	check("offer: stderr capture file opened", capture != NULL);
	saved_stderr = -1;
	if (capture != NULL) {
		(void)fflush(stderr);
		saved_stderr = dup(STDERR_FILENO);
		(void)dup2(fileno(capture), STDERR_FILENO);
		(void)fclose(capture);
	}

	/* Resets stub post counter and starts discovery. */
	kl_mutex_lock(&stub_post_lock);
	stub_post_count = 0U;
	stub_last_post_code = 0U;
	kl_mutex_unlock(&stub_post_lock);

	init_adv_state(&st, "offer-sink");
	error = kl_mutex_init(&st.lock);
	check("offer: mutex init succeeds", error == 0);
	error = adv_start(&st);
	check("offer: adv_start returns 0", error == 0);
	error = recv_adv_within(listener, 2000U, &adv);
	check("offer: received ADV packet", error == 0);

	/* Encrypts and sends a valid OFFER packet with distinct username and password. */
	memset(&plain, 0, sizeof(plain));
	memcpy(plain.nonce, adv.nonce, NETDISP_NONCE_LEN);
	plain.rdp_port = 43389U;
	(void)snprintf(plain.username, sizeof(plain.username), "peer-secret-user");
	(void)snprintf(plain.password, sizeof(plain.password), "peer-secret-pass");
	pkt_len = 0U;
	error = netdisp_offer_encrypt(adv.device_id,
				      adv.pk,
				      &plain,
				      pkt,
				      sizeof(pkt),
				      &pkt_len);
	check("offer: netdisp_offer_encrypt succeeds", error == 0);

	sender = NULL;
	error = kl_socket_open(KL_ADDRESS_IPV4, KL_SOCKET_DATAGRAM, 0U, &sender);
	check("offer: sender socket open", error == 0);
	if (error == 0) {
		kl_address_loopback(KL_ADDRESS_IPV4, adv.reply_port, &dst);
		error = kl_socket_send_to(sender, pkt, pkt_len, &dst, &sent_len);
		check("offer: OFFER datagram sent", error == 0 && sent_len == pkt_len);
		kl_socket_close(sender);
	}

	/* Waits for DISPSINK_POST_OFFER from the discovery thread. */
	kl_mutex_lock(&stub_post_lock);
	t0 = dispsink_now_ms();
	while (stub_post_count == 0U && dispsink_now_ms() - t0 < 2000ULL)
		(void)kl_cond_wait_for(&stub_post_cond, &stub_post_lock, 100U);
	posted = 0;
	if (stub_post_count == 1U && stub_last_post_code == DISPSINK_POST_OFFER)
		posted = 1;
	kl_mutex_unlock(&stub_post_lock);
	check("offer: DISPSINK_POST_OFFER posted", posted);

	/* Verifies offer target fields including portless IPv4 address. */
	kl_mutex_lock(&st.lock);
	check("offer: have_offer is set", st.have_offer == 1);
	check("offer: target host formatted as portless IPv4",
	      strcmp(st.offer_target.host, "127.0.0.1") == 0);
	check("offer: target port matches offer", st.offer_target.port == 43389U);
	check("offer: target user matches offer",
	      strcmp(st.offer_target.user, "peer-secret-user") == 0);
	check("offer: target password matches offer",
	      strcmp(st.offer_target.password, "peer-secret-pass") == 0);
	kl_mutex_unlock(&st.lock);

	/* Verifies adv_stop cleanly tears down after the thread already exited on have_offer. */
	t0 = dispsink_now_ms();
	adv_stop(&st);
	elapsed = dispsink_now_ms() - t0;
	check("offer: adv_stop after have_offer completes within 200 ms",
	      elapsed <= TEST_STOP_LIMIT_MS);
	check("offer: handles released after have_offer",
	      st.thread == NULL && st.socket == NULL && st.waker == NULL);

	/* Restores stderr and inspects captured diagnostic log output. */
	(void)fflush(stderr);
	if (saved_stderr >= 0) {
		(void)dup2(saved_stderr, STDERR_FILENO);
		(void)close(saved_stderr);
	}

	(void)unsetenv("DISPSINK_LOG");
	memset(log_buf, 0, sizeof(log_buf));
	reader = fopen(log_path, "rb");
	got = 0U;
	if (reader != NULL) {
		got = fread(log_buf, 1U, sizeof(log_buf) - 1U, reader);
		log_buf[got] = '\0';
		(void)fclose(reader);
	}

	check("log: DISPSINK_LOG=1 wrote OFFER line to stderr",
	      strstr(log_buf, "adv: OFFER ok from 127.0.0.1:43389") != NULL);
	check("log: peer username omitted from stderr log",
	      strstr(log_buf, "peer-secret-user") == NULL);
	check("log: peer password omitted from stderr log",
	      strstr(log_buf, "peer-secret-pass") == NULL);

	/* Verifies dispsink_log writes nothing to stderr when DISPSINK_LOG is unset. */
	(void)snprintf(log_path, sizeof(log_path), "%s/dispsink-silent.log", out_dir);
	capture = fopen(log_path, "wb");
	check("log: silent capture file opened", capture != NULL);
	saved_stderr = -1;
	if (capture != NULL) {
		(void)fflush(stderr);
		saved_stderr = dup(STDERR_FILENO);
		(void)dup2(fileno(capture), STDERR_FILENO);
		(void)fclose(capture);
	}

	dispsink_log("should-not-be-emitted");
	(void)fflush(stderr);
	if (saved_stderr >= 0) {
		(void)dup2(saved_stderr, STDERR_FILENO);
		(void)close(saved_stderr);
	}

	memset(log_buf, 0, sizeof(log_buf));
	reader = fopen(log_path, "rb");
	got = 0U;
	if (reader != NULL) {
		got = fread(log_buf, 1U, sizeof(log_buf) - 1U, reader);
		log_buf[got] = '\0';
		(void)fclose(reader);
	}

	check("log: silent when DISPSINK_LOG is unset", got == 0U);

	kl_mutex_destroy(&st.lock);
	return 0;
}

/* Verifies unparseable DISPSINK_ADV_HOST values are skipped without failure. */
static int
test_invalid_adv_host(void)
{
	struct dispsink_adv_state st;
	uint64_t t0;
	uint64_t elapsed;
	int error;

	/* Sets a syntactically invalid address and ensures start/stop succeed. */
	(void)setenv("DISPSINK_ADV_HOST", "not-an-ip-address", 1);
	(void)unsetenv("DISPSINK_LOG");
	init_adv_state(&st, "invalid-host-sink");
	error = kl_mutex_init(&st.lock);
	check("invalid-host: mutex init succeeds", error == 0);
	if (error != 0)
		return error;

	error = adv_start(&st);
	check("invalid-host: adv_start returns 0", error == 0);
	kl_thread_sleep(20U);

	t0 = dispsink_now_ms();
	adv_stop(&st);
	elapsed = dispsink_now_ms() - t0;
	check("invalid-host: adv_stop returns within 200 ms",
	      elapsed <= TEST_STOP_LIMIT_MS);

	kl_mutex_destroy(&st.lock);
	return 0;
}
