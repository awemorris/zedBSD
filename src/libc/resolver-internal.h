/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the zedBSD C library resolver internal interface.
 */

#ifndef KERN_RESOLVER_INTERNAL_H
#define KERN_RESOLVER_INTERNAL_H

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

#define DNS_TYPE_A 1U
#define DNS_TYPE_CNAME 5U
#define DNS_TYPE_PTR 12U
#define DNS_TYPE_AAAA 28U
#define DNS_MAX_ADDRESSES 8U
#define DNS_MAX_NAMESERVERS 3U

struct resolver_result {
	struct in_addr addresses[DNS_MAX_ADDRESSES];
	unsigned address_count;
	struct in6_addr addresses6[DNS_MAX_ADDRESSES];	/* AAAA (ws130-p004) */
	unsigned address6_count;
	char canonical[254];
	char ptr_name[254];
	char cname_chain[8][254];
	unsigned cname_count;
	uint32_t ttl;
	struct in_addr server;
	uint16_t port;
	int server_family;		/* the answering server's: AF_INET or AF_INET6 (ws177-p044) */
	struct in6_addr server6;
	uint32_t server6_scope;
};

/*
 * A name server of resolv.conf in its order: an IPv4 one, or an IPv6 one with
 * the interface of a link-local address (ws130-p004).
 */
struct resolver_server {
	int family;
	struct in_addr address;
	struct in6_addr address6;
	uint32_t scope;
};

/* A name's text with its NUL, and the most domains a search list holds (resolv.h's MAXDNSRCH). */
#define RESOLVER_NAME_LENGTH	254U
#define RESOLVER_SEARCH_MAX	6U

/* resolv.conf's options: their defaults and the most each takes. */
#define RESOLVER_NDOTS_DEFAULT		1U
#define RESOLVER_NDOTS_MAX		15U
#define RESOLVER_TIMEOUT_MS_DEFAULT	2000U
#define RESOLVER_TIMEOUT_MAX		30U
#define RESOLVER_ATTEMPTS_DEFAULT	2U
#define RESOLVER_ATTEMPTS_MAX		5U

/*
 * What resolv.conf says: the IPv4 name servers (servers, count; nslookup's),
 * every name server in its order, the search list (from a search or a
 * domain line), and the options: ndots, the wait of each try over UDP, the
 * tries of each server, and rotate.
 */
struct resolver_config {
	struct in_addr servers[DNS_MAX_NAMESERVERS];
	unsigned count;
	struct resolver_server list[DNS_MAX_NAMESERVERS];
	unsigned list_count;
	char search[RESOLVER_SEARCH_MAX][RESOLVER_NAME_LENGTH];
	unsigned search_count;
	unsigned ndots;
	unsigned timeout_ms;
	unsigned attempts;
	int rotate;
};

int resolver_dns_build_query(uint8_t *, size_t, uint16_t, const char *,
			     uint16_t, size_t *);
int resolver_dns_parse(const uint8_t *, size_t, uint16_t, const char *,
		       uint16_t, struct resolver_result *, int *);
int resolver_dns_matches(const uint8_t *, size_t, uint16_t, const char *,
			 uint16_t);
int resolver_dns_answers(const uint8_t *query, size_t query_length,
			 const uint8_t *message, size_t length);
int resolver_load_config(struct resolver_config *);
int64_t resolver_now_ms(void);
ssize_t resolver_stream_exchange(const struct sockaddr *server, socklen_t server_length,
				 const uint8_t *framed, size_t framed_length,
				 uint8_t *answer, size_t capacity, unsigned wait_ms);
int resolver_search_names(const char *name, unsigned ndots, const char *const *domains,
			  unsigned domain_count, char (*names)[RESOLVER_NAME_LENGTH],
			  unsigned capacity, unsigned *count);
int resolver_query_server(const char *, uint16_t, const struct in_addr *,
			  uint16_t, struct resolver_result *);
int resolver_query(const char *, uint16_t, struct resolver_result *);

/* IPv6 (ws130-p004): an address's PTR name, and whether a destination comes before IPv4 by its source (RFC 6724). */
int resolver_inet6_ptr_name(const uint8_t *address, char *output, size_t capacity);
int resolver_inet6_preferred(const uint8_t *destination, const uint8_t *source);

/*
 * ws177-p044: an IPv6 server named in text ("ADDRESS[%ZONE]") and asked,
 * whether an interface's address counts for AI_ADDRCONFIG (not loopback,
 * not link-local, and for IPv6 settled: not tentative nor duplicated), and
 * a host name cut to its first label (NI_NOFQDN).
 */
int resolver_parse_server6(char *text, struct resolver_server *server);
int resolver_query_server6(const char *name, uint16_t type, const struct in6_addr *address, uint32_t scope, uint16_t port, struct resolver_result *result);
int resolver_usable4(uint32_t address);
int resolver_usable6(const uint8_t *address, int settled);
void resolver_short_name(char *name);

/* A line of /etc/hosts that names a host: its address (IPv4 or IPv6) and its canonical (first) name. */
struct resolver_hosts_entry {
	int family;
	uint8_t address[16];
	char canonical[254];
};

int resolver_hosts_line(char *line, const char *name, struct resolver_hosts_entry *entry);

#endif
