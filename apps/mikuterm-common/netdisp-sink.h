/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The receiving side of Network Display (Display Mode): makes and sends
 * the advertisement, and receives and decrypts the offer.
 *
 * The core knows nothing of a terminal session or a window.  It owns a UDP
 * socket, the X25519 key of one waiting period and the advertisement built
 * from it; the caller keeps time (how often to advertise and how often to
 * look for an offer) and draws whatever it shows the user.  mikuterm's tab
 * and the stand-alone Android app both use it.
 */

#ifndef MIKUTERM_NETDISP_SINK_H
#define MIKUTERM_NETDISP_SINK_H

#include "netdisp-proto.h"
#include "rdp-hosts.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How often the caller advertises, in milliseconds. */
#define NETDISP_SINK_ADV_MS		2000U

/* How many extra unicast destinations the advertisement goes to. */
#define NETDISP_SINK_TARGETS		4U

/* How many datagrams one netdisp_sink_receive call reads at most. */
#define NETDISP_SINK_RECEIVE_MAX	16U

/* One waiting period's socket, key and advertisement (opaque). */
struct netdisp_sink;

/*
 * What the advertisement says about this device.
 *
 * name is the device name (NULL or empty: "DisplaySink").  device_id is
 * NETDISP_DEVICE_ID_LEN bytes the PC remembers the device by (NULL: a
 * random one).  width and height are the size the device would like (0:
 * 1280x720; otherwise clamped to 200..8192 and made even).  scale120 is the
 * scale in 1/120 units (0: 120).
 */
struct netdisp_sink_options {
	const char *name;
	const uint8_t *device_id;
	unsigned width;
	unsigned height;
	unsigned scale120;
};

/*
 * Opens a sink: makes the key and the advertisement and the UDP socket.
 *
 * Returns 0 and the sink in *out, or an errno value (ENOMEM, EIO, EINVAL)
 * with *out NULL and a fixed text saying what failed in *why (why may be
 * NULL).  *why is NULL on success.
 */
int netdisp_sink_open(const struct netdisp_sink_options *options, struct netdisp_sink **out, const char **why);

/* Closes the socket, wipes the key and frees the sink (NULL: nothing). */
void netdisp_sink_close(struct netdisp_sink *sink);

/*
 * Changes the name, the size and the scale in the advertisement.
 *
 * The key, the nonce, the device id, the socket and the extra destinations
 * stay, so an offer the PC is already sending still opens.  Returns 0, or
 * EINVAL (the advertisement does not encode; the old one is kept).
 */
int netdisp_sink_update(struct netdisp_sink *sink, const struct netdisp_sink_options *options);

/* Copies the advertisement (the public key, never the secret one). */
void netdisp_sink_adv(const struct netdisp_sink *sink, struct netdisp_adv *out);

/* Writes the verification code "XXXX-XXXX" the user compares with the PC's. */
void netdisp_sink_fingerprint(const struct netdisp_sink *sink, char out[10]);

/* Writes the broadcast destinations as "255.255.255.255, a.b.c.255, ...". */
void netdisp_sink_broadcasts(const struct netdisp_sink *sink, char *out, size_t size);

/* Writes this machine's own IPv4 addresses as "a.b.c.d, e.f.g.h" (empty: none). */
void netdisp_sink_addresses(const struct netdisp_sink *sink, char *out, size_t size);

/*
 * Adds a destination the advertisement is also sent to by unicast.
 *
 * address is in network order and port in host order.  Returns 0 (a
 * destination already added is not added again) or ENOSPC.
 */
int netdisp_sink_add_target(struct netdisp_sink *sink, uint32_t address, uint16_t port);

/* Sends the advertisement to the broadcast addresses and the added destinations. */
void netdisp_sink_advertise(struct netdisp_sink *sink);

/*
 * Reads waiting datagrams (at most NETDISP_SINK_RECEIVE_MAX) for an offer.
 *
 * Returns 0 and the PC to connect to in *out (the sender's address, the
 * port, the user and the password of the offer, and the advertised size),
 * EAGAIN (no offer yet) or EIO (the socket failed).
 */
int netdisp_sink_receive(struct netdisp_sink *sink, struct rdp_host_entry *out);

#ifdef __cplusplus
}
#endif

#endif
