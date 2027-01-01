/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Native zedBSD Display Sink (Target Mode) application (/usr/bin/dispsink).
 * Advertises availability on UDP 33890, receives encrypted OFFER packets
 * from a Display Sink Host (such as Win32 mikuterm), and transitions into
 * an RDP/H.264 viewer session using librdp + libmedia.
 */

#include "apps/terminal/common/netdisp-proto.h"
#include "userland/desktop/dispsink/identity.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/rdp/rdp-client.h"
#include "userland/desktop/librdp/rdp.h"

#include <keiland/keiland.h>

#include <crypto/crypto.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The window's size without one asked for: it fits every screen, and a double click fills the screen. */
#define DISPSINK_DEFAULT_W	960U
#define DISPSINK_DEFAULT_H	540U
#define DISPSINK_POST_OFFER	0x6473706fU
#define DISPSINK_ADV_POLL_MS	1000
#define DISPSINK_ADV_RX_BURST	64U
#define DISPSINK_CURSOR_HIDE_MS	1500ULL
#define DISPSINK_DBLCLICK_MS	400ULL
#define DISPSINK_DBLCLICK_PX	8.0
#define DISPSINK_DBLTAP_PX	24.0
/* How far a touch pad's fingers scroll for one notch of the other side's wheel (logical pixels; the window does not follow the compositor's scale). */
#define DISPSINK_NOTCH_PIXELS	60.0

#define DISPSINK_BG		KL_RGB(0x181c20U)
#define DISPSINK_CARD_BG	KL_RGB(0x222830U)
#define DISPSINK_CARD_BORDER	KL_RGB(0x36404eU)
#define DISPSINK_TEXT		KL_RGB(0xecf2f8U)
#define DISPSINK_MUTED		KL_RGB(0x9aa7b8U)
#define DISPSINK_ACCENT		KL_RGB(0x58a6ffU)

#define DISPSINK_FONT_PRIMARY	KEILAND_DATADIR "/fonts/keiland.ttf"
#define DISPSINK_FONT_FALLBACK	KEILAND_DATADIR "/fonts/keiland-fallback.ttf"

/*
 * State of the UDP discovery advertiser and encrypted offer receiver.
 *
 * The application initializes this record before starting the discovery
 * thread and tears it down through adv_stop once an offer arrives or the
 * window closes.  The mutex guards mutable display geometry and the received
 * offer target shared between the UI thread and the discovery thread.
 */
struct dispsink_adv_state {
	struct kl_app *app;
	struct kl_mutex lock;
	struct kl_thread *thread;
	struct kl_socket_waker *waker;
	struct kl_socket *socket;
	uint16_t reply_port;
	uint8_t device_id[NETDISP_DEVICE_ID_LEN];
	uint8_t sk[NETDISP_KEY_LEN];
	uint8_t pk[NETDISP_KEY_LEN];
	uint8_t nonce[NETDISP_NONCE_LEN];
	char fingerprint[10];
	char device_name[NETDISP_MAX_NAME_LEN + 1U];
	uint32_t width;
	uint32_t height;
	int have_offer;
	struct rdp_app_target offer_target;
};

static void dispsink_log(const char *fmt, ...);
static void adv_release(struct dispsink_adv_state *st);
static void send_adv_packet(struct dispsink_adv_state *st);
static void adv_thread_main(void *arg);
static int adv_start(struct dispsink_adv_state *st);
static void adv_stop(struct dispsink_adv_state *st);
static int canvas_fit(uint32_t **canvas, size_t *capacity, uint32_t width, uint32_t height);
static void send_wheel(struct rdp_app_session *session, int down, uint16_t px, uint16_t py);

/* Writes a diagnostic line to stderr when DISPSINK_LOG is set. */
static void
dispsink_log(
	const char *fmt,
	...)
{
	const char *enabled;
	va_list ap;

	/* Emits nothing unless diagnostic logging is enabled in the environment. */
	enabled = getenv("DISPSINK_LOG");
	if (enabled == NULL || enabled[0] == '\0')
		return;

	/* Formats the diagnostic message to standard error. */
	va_start(ap, fmt);
	(void)vfprintf(stderr, fmt, ap);
	(void)fprintf(stderr, "\n");
	va_end(ap);
}

/* Closes the discovery socket and poll waker and clears their pointers. */
static void
adv_release(
	struct dispsink_adv_state *st)
{
	/* Closes the UDP socket when open. */
	if (st->socket != NULL) {
		kl_socket_close(st->socket);
		st->socket = NULL;
	}

	/* Closes the poll waker when open. */
	if (st->waker != NULL) {
		kl_socket_waker_close(st->waker);
		st->waker = NULL;
	}
}

/* Encodes and transmits one discovery advertisement packet. */
static void
send_adv_packet(
	struct dispsink_adv_state *st)
{
	struct netdisp_adv adv;
	struct kl_address bcast;
	struct kl_address dst;
	uint8_t pkt[NETDISP_ADV_MAX_LEN];
	const char *adv_host;
	size_t pkt_len;
	size_t sent;
	uint8_t name_len;
	int encoded;
	int error;

	/* Snapshots the advertised identity, key, and preferred display geometry. */
	memset(&adv, 0, sizeof(adv));
	kl_mutex_lock(&st->lock);

	adv.flags = 0U;
	memcpy(adv.device_id, st->device_id, NETDISP_DEVICE_ID_LEN);
	memcpy(adv.nonce, st->nonce, NETDISP_NONCE_LEN);
	memcpy(adv.pk, st->pk, NETDISP_KEY_LEN);
	adv.reply_port = st->reply_port;
	if (st->width > 65535U) {
		adv.pref_width = 65535U;
	} else {
		adv.pref_width = (uint16_t)st->width;
	}
	if (st->height > 65535U) {
		adv.pref_height = 65535U;
	} else {
		adv.pref_height = (uint16_t)st->height;
	}
	adv.pref_scale120 = 120U;
	netdisp_sanitize_name(st->device_name, adv.device_name, &name_len);
	adv.name_len = name_len;

	kl_mutex_unlock(&st->lock);

	/* Encodes the discovery wire packet. */
	pkt_len = 0U;
	encoded = netdisp_adv_encode(&adv, pkt, sizeof(pkt), &pkt_len);
	if (encoded != 0)
		return;

	/* Broadcasts the advertisement on the LAN discovery port. */
	error = kl_address_parse("255.255.255.255",
				 (uint16_t)NETDISP_DISCOVERY_PORT,
				 &bcast);
	if (error == 0) {
		(void)kl_socket_send_to(st->socket,
					pkt,
					pkt_len,
					&bcast,
					&sent);
	}

	/* Also sends a unicast advertisement when an explicit IPv4 host is configured. */
	adv_host = getenv("DISPSINK_ADV_HOST");
	if (adv_host != NULL && adv_host[0] != '\0') {
		error = kl_address_parse(adv_host,
					 (uint16_t)NETDISP_DISCOVERY_PORT,
					 &dst);
		if (error == 0 && dst.family == KL_ADDRESS_IPV4) {
			(void)kl_socket_send_to(st->socket,
						pkt,
						pkt_len,
						&dst,
						&sent);
		}
	}
}

/* Periodically broadcasts advertisements and waits for an encrypted offer. */
static void
adv_thread_main(
	void *arg)
{
	struct dispsink_adv_state *st;
	struct kl_socket_wait waits[2];
	struct kl_address from;
	struct netdisp_offer_plain plain;
	uint8_t rx[NETDISP_OFFER_MAX_LEN + 64U];
	char ip_str[64];
	size_t ready;
	size_t rx_len;
	unsigned burst;
	int dec_rc;
	int error;

	/* Runs until stopped by the waker, a poll failure, or a valid offer. */
	st = (struct dispsink_adv_state *)arg;
	for (;;) {
		/* Sends the periodic discovery packet before waiting. */
		send_adv_packet(st);

		/* Waits for either the stop waker or incoming UDP datagrams. */
		memset(waits, 0, sizeof(waits));
		waits[0].waker = st->waker;
		waits[0].events = KL_SOCKET_READABLE;
		waits[1].socket = st->socket;
		waits[1].events = KL_SOCKET_READABLE;
		ready = 0U;
		error = kl_socket_poll(waits, 2U, DISPSINK_ADV_POLL_MS, &ready);
		if (error != 0)
			break;

		/* Exits promptly when stop has been requested. */
		if ((waits[0].ready & KL_SOCKET_READABLE) != 0U)
			break;

		/* Retries after timeout when the socket has neither data nor an error. */
		if ((waits[1].ready & (KL_SOCKET_READABLE | KL_SOCKET_FAILED)) == 0U)
			continue;

		/*
		 * Drains up to 64 waiting datagrams per wakeup so a flood of
		 * malformed packets cannot starve stop requests or advertisements.
		 */
		for (burst = 0U; burst < DISPSINK_ADV_RX_BURST; burst++) {
			/* Reads the next datagram or stops when the queue is drained. */
			rx_len = 0U;
			memset(&from, 0, sizeof(from));
			error = kl_socket_receive_from(st->socket,
						       rx,
						       sizeof(rx),
						       &from,
						       &rx_len);
			if (error != 0)
				break;

			/* Authenticates and decrypts the candidate offer. */
			memset(&plain, 0, sizeof(plain));
			dec_rc = netdisp_offer_decrypt(rx,
						       rx_len,
						       st->device_id,
						       st->sk,
						       st->pk,
						       st->nonce,
						       &plain);
			if (dec_rc != 0) {
				dispsink_log("adv: udp rx len=%zu decrypt_err=%d",
					     rx_len,
					     dec_rc);
				continue;
			}

			/* Formats the sender's IPv4 address without a port for the RDP target. */
			if (from.family != KL_ADDRESS_IPV4) {
				OPENSSL_cleanse(&plain, sizeof(plain));
				continue;
			}

			(void)snprintf(ip_str,
				       sizeof(ip_str),
				       "%u.%u.%u.%u",
				       (unsigned)from.bytes[0],
				       (unsigned)from.bytes[1],
				       (unsigned)from.bytes[2],
				       (unsigned)from.bytes[3]);
			dispsink_log("adv: OFFER ok from %s:%u",
				     ip_str,
				     (unsigned)plain.rdp_port);

			/* Publishes the first valid offer and wakes the UI thread. */
			kl_mutex_lock(&st->lock);

			if (!st->have_offer) {
				memset(&st->offer_target, 0, sizeof(st->offer_target));
				(void)snprintf(st->offer_target.host,
					       sizeof(st->offer_target.host),
					       "%s",
					       ip_str);
				st->offer_target.port = plain.rdp_port;
				(void)snprintf(st->offer_target.user,
					       sizeof(st->offer_target.user),
					       "%s",
					       plain.username);
				(void)snprintf(st->offer_target.password,
					       sizeof(st->offer_target.password),
					       "%s",
					       plain.password);
				st->offer_target.width = st->width;
				st->offer_target.height = st->height;
				st->have_offer = 1;
				kl_mutex_unlock(&st->lock);
				(void)kl_app_post(st->app, DISPSINK_POST_OFFER, NULL);
				OPENSSL_cleanse(&plain, sizeof(plain));
				return;
			}

			kl_mutex_unlock(&st->lock);
			OPENSSL_cleanse(&plain, sizeof(plain));
		}
	}
}

/* Opens the discovery socket and waker and starts the advertiser thread. */
static int
adv_start(
	struct dispsink_adv_state *st)
{
	struct kl_address bind_addr;
	struct kl_address local_addr;
	struct kl_thread_options topts;
	int key_rc;
	int error;

	/* Generates a fresh ephemeral keypair and nonce for this session. */
	key_rc = netdisp_generate_keypair(st->sk, st->pk, st->nonce);
	if (key_rc != 0)
		return EIO;

	/* Formats the verification code and resets offer reception state. */
	netdisp_fingerprint_hex(st->pk, st->nonce, st->fingerprint);
	st->have_offer = 0;

	/* Opens the nonblocking IPv4 UDP socket for advertisements and offers. */
	error = kl_socket_open(KL_ADDRESS_IPV4,
			       KL_SOCKET_DATAGRAM,
			       KL_SOCKET_NONBLOCKING,
			       &st->socket);
	if (error != 0)
		return error;

	/* Enables broadcast transmission, continuing if the platform refuses it. */
	(void)kl_socket_set_option(st->socket, KL_SOCKET_BROADCAST, 1);

	/* Binds an ephemeral local UDP port to receive encrypted offers. */
	kl_address_any(KL_ADDRESS_IPV4, 0U, &bind_addr);
	error = kl_socket_bind(st->socket, &bind_addr);
	if (error != 0) {
		adv_release(st);
		return error;
	}

	/* Reads the assigned local port to announce in discovery packets. */
	error = kl_socket_local_address(st->socket, &local_addr);
	if (error != 0) {
		adv_release(st);
		return error;
	}

	st->reply_port = local_addr.port;

	/* Opens the waker used to interrupt the discovery poll loop. */
	error = kl_socket_waker_open(&st->waker);
	if (error != 0) {
		adv_release(st);
		return error;
	}

	/* Starts the background discovery thread. */
	memset(&topts, 0, sizeof(topts));
	topts.run = adv_thread_main;
	topts.argument = st;
	topts.name = "dispsink-adv";
	topts.priority = KL_THREAD_PRIORITY_NORMAL;
	error = kl_thread_start(&topts, &st->thread);
	if (error != 0) {
		adv_release(st);
		return error;
	}

	/* Succeeded: discovery is running. */
	return 0;
}

/* Signals the discovery thread to stop, joins it, and releases its handles. */
static void
adv_stop(
	struct dispsink_adv_state *st)
{
	/* Rings the waker so the discovery poll returns promptly. */
	if (st->waker != NULL)
		kl_socket_waker_ring(st->waker);

	/* Joins the discovery thread if it was started. */
	if (st->thread != NULL) {
		(void)kl_thread_join(st->thread);
		st->thread = NULL;
	}

	/* Releases the socket and waker now that no thread references them. */
	adv_release(st);
}

/*
 * Makes the canvas hold a frame of WIDTH by HEIGHT words, CAPACITY being
 * the words it holds.  The canvas is only ever made larger, and stays as it
 * was when there is no memory: nothing may be drawn or shown then, for a
 * frame is always read at the window's size.  Returns 0, or ENOMEM.
 */
static int
canvas_fit(
	uint32_t **canvas,
	size_t *capacity,
	uint32_t width,
	uint32_t height)
{
	uint32_t *larger;
	uint64_t need;

	/* The words of the frame, which a 32-bit size may not hold. */
	need = (uint64_t)width * (uint64_t)height;
	if (need > SIZE_MAX / sizeof(**canvas))
		return ENOMEM;

	/* Large enough already. */
	if ((size_t)need <= *capacity)
		return 0;

	/* A larger one. */
	larger = (uint32_t *)realloc(*canvas, (size_t)need * sizeof(**canvas));
	if (larger == NULL)
		return ENOMEM;

	/* Succeeded. */
	*canvas = larger;
	*capacity = (size_t)need;
	return 0;
}

static void
draw_waiting_screen(
	struct kl_window *win,
	struct kl_text *text,
	int have_text,
	const struct dispsink_adv_state *st,
	uint32_t **canvas_store,
	size_t *canvas_cap,
	uint32_t w,
	uint32_t h)
{
	uint32_t *canvas;
	int error;
	struct kl_canvas c;
	struct kl_rect full;
	float cw;
	float ch;
	float cx;
	float cy;
	char line1[160];
	char line2[160];

	/* Nothing to draw on a window without an area. */
	if (w == 0U || h == 0U)
		return;

	/* Without memory for the frame nothing is shown; the next event that draws tries again. */
	error = canvas_fit(canvas_store, canvas_cap, w, h);
	if (error != 0)
		return;
	canvas = *canvas_store;

	if (kl_canvas_init(&c, canvas, (size_t)w, (int)w, (int)h) != 0)
		return;
	full.x = 0;
	full.y = 0;
	full.width = (int)w;
	full.height = (int)h;
	kl_canvas_fill(&c, &full, DISPSINK_BG);

	cw = w > 540U ? 480.0f : (float)w * 0.85f;
	ch = h > 280U ? 210.0f : (float)h * 0.75f;
	cx = ((float)w - cw) * 0.5f;
	cy = ((float)h - ch) * 0.5f;
	kl_canvas_round(&c, cx, cy, cw, ch, 12.0f, DISPSINK_CARD_BG);
	kl_canvas_round_border(&c, cx, cy, cw, ch, 12.0f, 1.0f, DISPSINK_CARD_BORDER);

	if (have_text) {
		int tx = (int)cx + 28;
		int ty = (int)cy + 46;
		int max_w = (int)cw - 56;
		const char *title = "DisplaySync TV";

		(void)kl_text_draw_fit(text, &c, tx, ty, title, 22U, 1, max_w, DISPSINK_TEXT);
		snprintf(line1, sizeof(line1), "Device: %s (%ux%u)",
			 st->device_name, (unsigned)w, (unsigned)h);
		(void)kl_text_draw_fit(text, &c, tx, ty + 38, line1, 15U, 0, max_w, DISPSINK_MUTED);
		snprintf(line2, sizeof(line2), "Verification code: %s", st->fingerprint);
		(void)kl_text_draw_fit(text, &c, tx, ty + 74, line2, 18U, 1, max_w, DISPSINK_ACCENT);

		/* What to do next, on the other computer; and the way in and out of the full screen, which nothing shows. */
		(void)kl_text_draw_fit(text, &c, tx, ty + 110, "On the other computer, choose this device in Settings, Display.", 14U, 0, max_w, DISPSINK_MUTED);
		(void)kl_text_draw_fit(text, &c, tx, ty + 134, "Double-click for the full screen, and again to leave it.", 14U, 0, max_w, DISPSINK_MUTED);
	}
	kl_canvas_release(&c);
	(void)kl_window_present(win, canvas, (size_t)w);
}

static uint64_t
dispsink_now_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0ULL;
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void
compute_letterbox(
	uint32_t win_w,
	uint32_t win_h,
	uint32_t src_w,
	uint32_t src_h,
	uint32_t *dx,
	uint32_t *dy,
	uint32_t *dw,
	uint32_t *dh)
{
	uint32_t w;
	uint32_t h;

	if (win_w == 0U || win_h == 0U || src_w == 0U || src_h == 0U) {
		*dx = 0U;
		*dy = 0U;
		*dw = win_w;
		*dh = win_h;
		return;
	}
	if ((uint64_t)win_w * (uint64_t)src_h <= (uint64_t)win_h * (uint64_t)src_w) {
		w = win_w;
		h = (uint32_t)(((uint64_t)win_w * (uint64_t)src_h) / (uint64_t)src_w);
	} else {
		h = win_h;
		w = (uint32_t)(((uint64_t)win_h * (uint64_t)src_w) / (uint64_t)src_h);
	}
	if (w == 0U)
		w = 1U;
	if (h == 0U)
		h = 1U;
	*dw = w;
	*dh = h;
	*dx = (win_w - w) / 2U;
	*dy = (win_h - h) / 2U;
}

/*
 * Draws the remote picture in the middle of a frame of the window's size
 * and shows it.  Returns 1, or 0 without memory for the frame: nothing is
 * shown then, and the next frame tries again.
 */
static int
present_rdp_canvas(
	struct kl_window *win,
	struct rdp_app_session *session,
	uint32_t **canvas_store,
	size_t *canvas_cap,
	uint32_t w,
	uint32_t h,
	uint32_t **src_buf,
	size_t *src_cap)
{
	uint32_t *canvas;
	int error;
	size_t i;
	size_t total;
	uint32_t fw = 0U;
	uint32_t fh = 0U;
	uint32_t dx;
	uint32_t dy;
	uint32_t dw;
	uint32_t dh;
	uint32_t y;
	uint32_t x;

	/* The memory of a frame of the window's size. */
	error = canvas_fit(canvas_store, canvas_cap, w, h);
	if (error != 0)
		return 0;
	canvas = *canvas_store;

	total = (size_t)w * (size_t)h;
	for (i = 0U; i < total; i++)
		canvas[i] = 0xFF000000U;

	if (rdp_app_session_frame_size(session, &fw, &fh) != 0 && fw > 0U && fh > 0U) {
		size_t need = (size_t)fw * (size_t)fh;
		if (need > *src_cap) {
			uint32_t *nb = (uint32_t *)realloc(*src_buf, need * sizeof(uint32_t));
			if (nb != NULL) {
				*src_buf = nb;
				*src_cap = need;
			}
		}
		if (*src_buf != NULL && *src_cap >= need &&
		    rdp_app_session_copy_frame(session, *src_buf, fw, fh) != 0) {
			compute_letterbox(w, h, fw, fh, &dx, &dy, &dw, &dh);
			if (dw == fw && dh == fh) {
				for (y = 0U; y < dh; y++) {
					memcpy(canvas + (size_t)(dy + y) * w + dx,
					       *src_buf + (size_t)y * fw,
					       (size_t)dw * sizeof(uint32_t));
				}
			} else {
				for (y = 0U; y < dh; y++) {
					uint32_t sy = (uint32_t)(((uint64_t)y * fh) / dh);
					const uint32_t *srow = *src_buf + (size_t)sy * fw;
					uint32_t *drow = canvas + (size_t)(dy + y) * w + dx;
					for (x = 0U; x < dw; x++) {
						uint32_t sx = (uint32_t)(((uint64_t)x * fw) / dw);
						drow[x] = srow[sx];
					}
				}
			}
		}
	}

	/* Succeeded: the frame is handed to the window. */
	(void)kl_window_present(win, canvas, (size_t)w);
	return 1;
}

static void
handle_rdp_window_event(
	struct rdp_app_session *session,
	const struct kl_window_event *ev,
	uint32_t win_w,
	uint32_t win_h,
	double *scroll_way)
{
	uint16_t scan;
	uint16_t flags;
	uint16_t btn_flag;
	uint16_t px;
	uint16_t py;
	uint32_t fw = win_w;
	uint32_t fh = win_h;
	uint32_t dx;
	uint32_t dy;
	uint32_t dw;
	uint32_t dh;
	double vx;
	double vy;

	if (ev->kind == KL_WINDOW_KEY) {
		if (rdp_evdev_to_scancode(ev->code, &scan, &flags) != 0) {
			if (ev->pressed == 0)
				flags |= RDP_KBD_FLAG_RELEASE;
			rdp_app_session_send_key(session, scan, flags);
		}
		return;
	}
	(void)rdp_app_session_frame_size(session, &fw, &fh);
	compute_letterbox(win_w, win_h, fw, fh, &dx, &dy, &dw, &dh);
	vx = ev->x - (double)dx;
	vy = ev->y - (double)dy;
	if (vx < 0.0)
		vx = 0.0;
	if (vy < 0.0)
		vy = 0.0;
	if (dw > 0U && dh > 0U) {
		vx = (vx * (double)fw) / (double)dw;
		vy = (vy * (double)fh) / (double)dh;
	}
	if (vx >= (double)fw)
		vx = (double)(fw > 0U ? fw - 1U : 0U);
	if (vy >= (double)fh)
		vy = (double)(fh > 0U ? fh - 1U : 0U);
	px = (uint16_t)vx;
	py = (uint16_t)vy;
	if (ev->kind == KL_WINDOW_MOTION) {
		rdp_app_session_send_mouse(session, RDP_PTR_FLAG_MOVE, px, py);
	} else if (ev->kind == KL_WINDOW_BUTTON) {
		btn_flag = 0U;
		if (ev->code == KL_BUTTON_LEFT)
			btn_flag = RDP_PTR_FLAG_BUTTON1;
		else if (ev->code == KL_BUTTON_RIGHT)
			btn_flag = RDP_PTR_FLAG_BUTTON2;
		else if (ev->code == KL_BUTTON_MIDDLE)
			btn_flag = RDP_PTR_FLAG_BUTTON3;
		if (btn_flag != 0U) {
			if (ev->pressed != 0)
				btn_flag |= RDP_PTR_FLAG_DOWN;
			rdp_app_session_send_mouse(session, btn_flag, px, py);
		}
	} else if (ev->kind == KL_WINDOW_AXIS_STOP) {
		/* Fingers lifted from the touch pad leave no way behind. */
		*scroll_way = 0.0;
	} else if (ev->kind == KL_WINDOW_AXIS && ev->dy != 0.0) {
		/* A wheel's turn is one notch. */
		if (ev->axis_source != KL_AXIS_SOURCE_FINGER) {
			send_wheel(session, ev->dy > 0.0, px, py);
			return;
		}

		/* A touch pad's fingers turn a notch for each length they go; a turn the other way starts again. */
		if ((*scroll_way > 0.0 && ev->dy < 0.0) || (*scroll_way < 0.0 && ev->dy > 0.0))
			*scroll_way = 0.0;
		*scroll_way += ev->dy;
		while (*scroll_way >= DISPSINK_NOTCH_PIXELS) {
			*scroll_way -= DISPSINK_NOTCH_PIXELS;
			send_wheel(session, 1, px, py);
		}
		while (*scroll_way <= -DISPSINK_NOTCH_PIXELS) {
			*scroll_way += DISPSINK_NOTCH_PIXELS;
			send_wheel(session, 0, px, py);
		}
	}
}

/* One notch of the other side's wheel at a place, down or up. */
static void
send_wheel(
	struct rdp_app_session *session,
	int down,
	uint16_t px,
	uint16_t py)
{
	uint16_t flags;

	flags = RDP_PTR_FLAG_WHEEL;
	if (down)
		flags |= (uint16_t)(120U & 0x01FFU);
	else
		flags |= (uint16_t)(RDP_PTR_FLAG_WHEEL_NEGATIVE | ((-120) & 0x00FFU));
	rdp_app_session_send_mouse(session, flags, px, py);
}

static int
parse_args(
	int argc,
	char **argv,
	uint32_t *width,
	uint32_t *height,
	int *fullscreen,
	char *name,
	size_t name_cap)
{
	int i;
	long val;

	*width = DISPSINK_DEFAULT_W;
	*height = DISPSINK_DEFAULT_H;
	*fullscreen = 0;
	if (gethostname(name, name_cap) != 0 || name[0] == '\0')
		snprintf(name, name_cap, "zedBSD Display Sink");
	name[name_cap - 1U] = '\0';

	for (i = 1; i < argc; i++) {
		if (strncmp(argv[i], "--width=", 8) == 0) {
			val = strtol(argv[i] + 8, NULL, 10);
			if (val < 200 || val > 8192)
				return EINVAL;
			*width = ((uint32_t)val + 1U) & ~1U;
		} else if (strncmp(argv[i], "--height=", 9) == 0) {
			val = strtol(argv[i] + 9, NULL, 10);
			if (val < 200 || val > 8192)
				return EINVAL;
			*height = ((uint32_t)val + 1U) & ~1U;
		} else if (strcmp(argv[i], "--fullscreen") == 0) {
			*fullscreen = 1;
		} else if (strncmp(argv[i], "--name=", 7) == 0) {
			snprintf(name, name_cap, "%s", argv[i] + 7);
		} else {
			return EINVAL;
		}
	}
	return 0;
}

int
main(
	int argc,
	char **argv)
{
	uint32_t win_w;
	uint32_t win_h;
	int fullscreen;
	struct dispsink_adv_state adv;
	struct kl_app_options aopts;
	struct kl_app *app;
	struct kl_window_options wopts;
	struct kl_window *win;
	struct kl_text text;
	int have_text;
	uint32_t *canvas;
	size_t canvas_cap;
	uint32_t *src_buf = NULL;
	size_t src_cap = 0U;
	struct rdp_app_session *session;
	struct kl_app_event ev;
	int running;
	int cursor_hidden = 0;
	uint64_t last_motion_ms = 0ULL;
	uint64_t last_click_ms = 0ULL;
	double last_click_x = 0.0;
	double last_click_y = 0.0;
	uint64_t last_tap_ms = 0ULL;
	double last_tap_x = 0.0;
	double last_tap_y = 0.0;
	double scroll_way = 0.0;
	int rc;

	memset(&adv, 0, sizeof(adv));

	if (parse_args(argc, argv, &win_w, &win_h, &fullscreen,
		       adv.device_name, sizeof(adv.device_name)) != 0) {
		fprintf(stderr,
			"usage: dispsink [--width=W] [--height=H] [--fullscreen] [--name=NAME]\n");
		return 1;
	}
	adv.width = win_w;
	adv.height = win_h;

	/* Loads or generates the persistent peer identifier before starting discovery. */
	rc = dispsink_identity(adv.device_id);
	if (rc != 0) {
		fprintf(stderr, "dispsink: failed to initialize device identity\n");
		return 1;
	}

	if (kl_mutex_init(&adv.lock) != 0) {
		fprintf(stderr, "dispsink: kl_mutex_init failed\n");
		return 1;
	}

	memset(&aopts, 0, sizeof(aopts));
	aopts.application = "dispsink";
	app = kl_app_open(&aopts);
	if (app == NULL) {
		fprintf(stderr, "dispsink: kl_app_open failed\n");
		kl_mutex_destroy(&adv.lock);
		return 1;
	}
	adv.app = app;

	memset(&wopts, 0, sizeof(wopts));
	wopts.application = "dispsink";
	wopts.title = "DisplaySync TV";
	wopts.width = win_w;
	wopts.height = win_h;
	wopts.fullscreen = fullscreen;
	wopts.present = KL_PRESENT_SHM;
	win = kl_app_window_create(app, &wopts);
	if (win == NULL) {
		fprintf(stderr, "dispsink: kl_window_open failed\n");
		kl_app_close(app);
		kl_mutex_destroy(&adv.lock);
		return 1;
	}

	memset(&text, 0, sizeof(text));
	have_text = (kl_text_open(&text, DISPSINK_FONT_PRIMARY, DISPSINK_FONT_FALLBACK) == 0);

	canvas_cap = (size_t)win_w * (size_t)win_h;
	canvas = (uint32_t *)calloc(canvas_cap, sizeof(*canvas));
	if (canvas == NULL) {
		if (have_text)
			kl_text_close(&text);
		kl_window_close(win);
		kl_app_close(app);
		kl_mutex_destroy(&adv.lock);
		return 1;
	}

	if (adv_start(&adv) != 0) {
		fprintf(stderr, "dispsink: failed to start UDP discovery\n");
		free(canvas);
		if (have_text)
			kl_text_close(&text);
		kl_window_close(win);
		kl_app_close(app);
		kl_mutex_destroy(&adv.lock);
		return 1;
	}
	draw_waiting_screen(win, &text, have_text, &adv, &canvas, &canvas_cap, win_w, win_h);

	session = NULL;
	running = 1;
	{
		int logged_first_frame = 0;
	while (running != 0) {
		int timeout_ms = (session != NULL && !cursor_hidden) ? 250 : -1;
		rc = kl_app_dispatch(app, timeout_ms);
		if (rc != 0)
			break;
		if (session != NULL && !cursor_hidden &&
		    dispsink_now_ms() - last_motion_ms >= DISPSINK_CURSOR_HIDE_MS) {
			kl_window_set_cursor_hidden(win, 1);
			cursor_hidden = 1;
		}
		for (;;) {
			rc = kl_app_take(app, &ev);
			if (rc == 0)
				break;
			if (ev.kind == KL_APP_WINDOW && ev.window == win) {
				if (ev.input.kind == KL_WINDOW_CLOSE) {
					running = 0;
					break;
				}
				if (ev.input.kind == KL_WINDOW_RESIZE) {
					uint32_t rw = win_w;
					uint32_t rh = win_h;
					if (kl_window_present_resize(win, &rw, &rh) == 0 &&
					    rw > 0U && rh > 0U) {
						win_w = rw;
						win_h = rh;
						kl_mutex_lock(&adv.lock);
						adv.width = (rw + 1U) & ~1U;
						adv.height = (rh + 1U) & ~1U;
						kl_mutex_unlock(&adv.lock);
						if (session != NULL) {
							rdp_app_session_request_resize(session, rw, rh);
							(void)present_rdp_canvas(win, session, &canvas, &canvas_cap, rw, rh, &src_buf, &src_cap);
						} else {
							draw_waiting_screen(win, &text, have_text, &adv, &canvas, &canvas_cap, rw, rh);
						}
					}
					continue;
				}

				/* Esc leaves the full screen while nothing is shown (it is the other computer's afterwards). */
				if (ev.input.kind == KL_WINDOW_KEY &&
				    ev.input.code == KL_KEY_ESC &&
				    ev.input.pressed != 0 &&
				    session == NULL &&
				    kl_window_fullscreen(win))
					kl_window_set_fullscreen(win, 0);

				/* A double click turns the full screen over. */
				if (ev.input.kind == KL_WINDOW_BUTTON &&
				    ev.input.code == KL_BUTTON_LEFT &&
				    ev.input.pressed != 0) {
					uint64_t now_ms = dispsink_now_ms();
					if (last_click_ms != 0ULL &&
					    now_ms - last_click_ms <= DISPSINK_DBLCLICK_MS &&
					    fabs(ev.input.x - last_click_x) <= DISPSINK_DBLCLICK_PX &&
					    fabs(ev.input.y - last_click_y) <= DISPSINK_DBLCLICK_PX) {
						kl_window_set_fullscreen(win, !kl_window_fullscreen(win));
						last_click_ms = 0ULL;
					} else {
						last_click_ms = now_ms;
						last_click_x = ev.input.x;
						last_click_y = ev.input.y;
					}
				}
				if (ev.input.kind == KL_WINDOW_TOUCH_DOWN) {
					uint64_t now_ms = dispsink_now_ms();
					if (last_tap_ms != 0ULL &&
					    now_ms - last_tap_ms <= DISPSINK_DBLCLICK_MS &&
					    fabs(ev.input.x - last_tap_x) <= DISPSINK_DBLTAP_PX &&
					    fabs(ev.input.y - last_tap_y) <= DISPSINK_DBLTAP_PX) {
						kl_window_set_fullscreen(win, !kl_window_fullscreen(win));
						last_tap_ms = 0ULL;
					} else {
						last_tap_ms = now_ms;
						last_tap_x = ev.input.x;
						last_tap_y = ev.input.y;
					}
				}
				if (session != NULL) {
					if (ev.input.kind == KL_WINDOW_MOTION) {
						if (cursor_hidden) {
							kl_window_set_cursor_hidden(win, 0);
							cursor_hidden = 0;
						}
						last_motion_ms = dispsink_now_ms();
					}
					handle_rdp_window_event(session, &ev.input, win_w, win_h, &scroll_way);
				}
			} else if (ev.kind == KL_APP_POST &&
				   ev.code == DISPSINK_POST_OFFER) {
				struct rdp_app_target target;
				int start_rc;

				if (session != NULL)
					continue;
				logged_first_frame = 0;
				kl_mutex_lock(&adv.lock);
				target = adv.offer_target;
				kl_mutex_unlock(&adv.lock);
				adv_stop(&adv);
				dispsink_log("ui: starting rdp_app_session_start %s:%u", target.host, (unsigned)target.port);
				start_rc = rdp_app_session_start(app, win, &target, &session);
				dispsink_log("ui: rdp_app_session_start rc=%d", start_rc);
				OPENSSL_cleanse(target.password, sizeof(target.password));
				if (start_rc != 0) {
					session = NULL;
					if (adv_start(&adv) == 0)
						draw_waiting_screen(win, &text, have_text, &adv, &canvas, &canvas_cap, win_w, win_h);
					else
						running = 0;
				} else {
					kl_window_set_cursor_hidden(win, 1);
					cursor_hidden = 1;
				}
			} else if (ev.kind == KL_APP_POST &&
				   ev.code == RDP_APP_POST_FRAME) {
				if (session != NULL) {
					int shown;

					shown = present_rdp_canvas(win, session, &canvas, &canvas_cap, win_w, win_h, &src_buf, &src_cap);
					if (shown && logged_first_frame < 3) {
						uint32_t cx = win_w / 2U;
						uint32_t cy = win_h / 2U;
						uint32_t px = canvas[(size_t)cy * win_w + cx];
						logged_first_frame++;
						dispsink_log("ui: frame %d presented %ux%u center=0x%08x",
						    logged_first_frame, win_w, win_h, px);
					}
				}
			} else if (ev.kind == KL_APP_POST &&
				   ev.code == RDP_APP_POST_END) {
				dispsink_log("ui: RDP_APP_POST_END");
				if (cursor_hidden) {
					kl_window_set_cursor_hidden(win, 0);
					cursor_hidden = 0;
				}
				if (session != NULL) {
					rdp_app_session_stop(session);
					session = NULL;
				}
				if (adv_start(&adv) == 0)
					draw_waiting_screen(win, &text, have_text, &adv, &canvas, &canvas_cap, win_w, win_h);
				else
					running = 0;
			}
		}
	}
	}

	if (cursor_hidden)
		kl_window_set_cursor_hidden(win, 0);
	if (session != NULL)
		rdp_app_session_stop(session);
	adv_stop(&adv);
	free(src_buf);
	free(canvas);
	if (have_text)
		kl_text_close(&text);
	kl_window_close(win);
	kl_app_close(app);
	kl_mutex_destroy(&adv.lock);
	return 0;
}
