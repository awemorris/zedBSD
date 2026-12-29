/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Worker thread running librdp, TLS (libssl), and H.264 decoding for
 * an RDP tab in mikuterm.
 */

#ifndef MIKUTERM_RDP_THREAD_H
#define MIKUTERM_RDP_THREAD_H

#include "rdp-decoder.h"
#include "rdp-hosts.h"
#include "rdp-tab.h"

#include "userland/desktop/librdp/rdp-known.h"
#include "userland/desktop/librdp/rdp-tls.h"

#include <stddef.h>

#define RDP_THREAD_VERIFY_NONE	0	/* a network display's one-time user */
#define RDP_THREAD_VERIFY_PIN	1

/*
 * Arguments passed to the detached RDP worker thread.
 */
struct rdp_thread_args {
	struct rdp_tab *tab;
	struct rdp_host_entry target;
	const struct rdp_decoder_ops *decoder_ops;
	unsigned connect_timeout;
	int verify;
	char pin[RDP_KNOWN_FINGERPRINT];
};

int rdp_thread_start(struct rdp_tab *tab, const struct rdp_host_entry *target,
		     const struct rdp_decoder_ops *decoder_ops,
		     unsigned connect_timeout, int verify, const char *pin);

/*
 * Connects to the server up to the end of the TLS handshake, sends no name or password, and closes.
 * 0 with *trust and the fingerprint, or an errno value: EOPNOTSUPP for a server that asks for network
 * level authentication, EPROTONOSUPPORT for one without TLS, and the connection's own errors.
 */
int rdp_thread_probe(const struct rdp_host_entry *target, const char *pin, unsigned connect_timeout,
		     enum rdp_tls_trust *trust, char *fingerprint, size_t size);

#endif
