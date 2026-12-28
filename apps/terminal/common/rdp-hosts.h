/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Parser and formatter for mikuterm's rdp/hosts configuration file and
 * target host specifications.
 */

#ifndef MIKUTERM_RDP_HOSTS_H
#define MIKUTERM_RDP_HOSTS_H

#include <stddef.h>
#include <stdint.h>

/* Maximum number of RDP host blocks read from rdp/hosts. */
#define RDP_HOSTS_MAX		32U

/* Room for the longest host with its port, as rdp_hosts_address_text writes them. */
#define RDP_HOSTS_ADDRESS_MAX	272U

/*
 * One RDP host profile parsed from rdp/hosts or a typed target string.
 * host_name is kept without the brackets of an IPv6 literal.
 */
struct rdp_host_entry {
	char name[128];
	char host_name[256];
	uint16_t port;
	char user[128];
	char domain[128];
	char password[128];
	uint32_t width;
	uint32_t height;
};

/*
 * Collection of RDP host profiles read from rdp/hosts.  dropped counts the
 * Host blocks over RDP_HOSTS_MAX that the parse could not keep: a list with
 * a dropped block must not be written back over its file.
 */
struct rdp_host_list {
	struct rdp_host_entry entries[RDP_HOSTS_MAX];
	unsigned count;
	unsigned dropped;
};

int rdp_hosts_parse(const char *text, size_t size, uint16_t default_port,
		    struct rdp_host_list *list);
int rdp_hosts_format(const struct rdp_host_list *list, char **out,
		     size_t *out_size);
int rdp_hosts_parse_target(const char *spec, uint16_t default_port,
			   struct rdp_host_entry *out);
int rdp_hosts_text_valid(const char *text);
int rdp_hosts_address_text(const char *host, uint16_t port, char *out,
			   size_t size);

#endif
