/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library resolver support.
 */

#include "resolver-internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/if.h>
#include <netdb.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>

/* The longest line of resolv.conf read, and the most words of one taken. */
#define RESOLVER_CONF_LINE	1024
#define RESOLVER_CONF_WORDS	16U

/* One address question asked together with another on one socket. */
struct resolver_question {
	uint16_t type;
	int asked;
	int done;
	int error;
	struct resolver_result result;
};

static uint32_t resolver_counter;
static volatile uint32_t resolver_fork_reseed;
static pthread_mutex_t resolver_counter_lock = PTHREAD_MUTEX_INITIALIZER;

static int resolver_follow_alias(const struct resolver_config *config, uint16_t type, const struct sockaddr *server, socklen_t server_length, struct resolver_result *result, unsigned depth, int error);
static void resolver_exchange(const struct resolver_config *config, const char *name, struct resolver_question **pending, unsigned count, const struct sockaddr *server, socklen_t server_length);
static void resolver_query_both(const struct resolver_config *config, const char *name, struct resolver_question *questions, unsigned count);
static void resolver_config_line(char *line, struct resolver_config *config);
static void resolver_config_domain(char *word, struct resolver_config *config);
static void resolver_config_option(const char *word, struct resolver_config *config);
static int resolver_option_number(const char *word, const char *prefix, unsigned *value);
static unsigned resolver_first_server(const struct resolver_config *config);
static socklen_t resolver_server_address(const struct resolver_server *entry, uint16_t port, struct sockaddr_storage *address);
static unsigned resolver_rotation;
static int resolver_query_server_depth(const struct resolver_config *config, const char *name, uint16_t type, const struct sockaddr *server, socklen_t server_length, struct resolver_result *result, unsigned depth);
static int resolver_same_peer(const struct sockaddr *server, const struct sockaddr_storage *source);
static uint16_t query_id(const char *name);
static int tcp_query(const struct sockaddr *server, socklen_t server_length, const uint8_t *query, size_t query_length, uint16_t id, const char *name, uint16_t type, unsigned wait_ms, struct resolver_result *result);
static ssize_t resolver_stream_talk(int descriptor, const struct sockaddr *server, socklen_t server_length, const uint8_t *framed, size_t framed_length, uint8_t *answer, size_t capacity, int64_t deadline);
static int resolver_stream_wait(int descriptor, short events, int64_t deadline);
static int resolver_stream_send(int descriptor, const uint8_t *buffer, size_t length, int64_t deadline);
static int resolver_stream_receive(int descriptor, uint8_t *buffer, size_t length, int64_t deadline);
static int parse_service(const char *service, const char *protocol, uint16_t *port);
static int make_ptr_name(struct in_addr address, char *output, size_t capacity);

/* The flags getaddrinfo and getnameinfo take (ws130-p004). */
#define GAI_FLAGS	(AI_PASSIVE | AI_CANONNAME | AI_NUMERICHOST | AI_NUMERICSERV | AI_ALL | AI_ADDRCONFIG | AI_V4MAPPED)
#define GNI_FLAGS	(NI_NUMERICHOST | NI_NUMERICSERV | NI_NAMEREQD | NI_NOFQDN | NI_DGRAM | NI_NUMERICSCOPE)

/* How many addresses getaddrinfo gives at most: the A and the AAAA records. */
#define GAI_ADDRESSES	(2U * DNS_MAX_ADDRESSES)

/* One address getaddrinfo found: IPv4, or IPv6 with its scope. */
struct gai_address {
	int family;
	struct in_addr address;
	struct in6_addr address6;
	uint32_t scope;
};

/* The addresses getaddrinfo found, in their order, and the canonical name. */
struct gai_list {
	struct gai_address items[GAI_ADDRESSES];
	unsigned count;
	char canonical[254];
};

static void gai_add4(struct gai_list *list, struct in_addr address, int mapped);
static void gai_add6(struct gai_list *list, const struct in6_addr *address, uint32_t scope);
static void gai_unnamed(struct gai_list *list, int family, int flags);
static int gai_numeric(const char *node, int family, int flags, struct gai_list *list);
static int gai_hosts(const char *node, int family, int flags, struct gai_list *list);
static int gai_lookup(const char *node, int family, int flags, int reach4, int reach6, struct gai_list *list);
static int gai_lookup_name(const struct resolver_config *config, const char *name, int family, int flags, int reach4, int reach6, struct gai_list *list);
static int gai_source(const struct gai_address *item, struct sockaddr_storage *source);
static void gai_reachable_only(struct gai_list *list, int configured, int have4, int have6);
static int gai_configured(int *have4, int *have6);
static int gai_service_name(uint16_t port, int flags, char *service, socklen_t service_length);
static void gai_order(struct gai_list *list);
static int gai_build(const struct gai_list *list, uint16_t port, int socktype, int protocol, int flags, struct addrinfo **output);
static int gni_numeric6(const struct sockaddr_in6 *inet6, int flags, char *host, socklen_t host_length);

/*
 * Implements the resolver load config operation.
 */
int
resolver_load_config(
	struct resolver_config *config)
{
	char line[RESOLVER_CONF_LINE];
	FILE *file;
	size_t length;
	int overlong;

	/* The defaults, which a file without options keeps. */
	if (config == NULL)
		return EAI_FAIL;
	memset(config, 0, sizeof(*config));
	config->ndots = RESOLVER_NDOTS_DEFAULT;
	config->timeout_ms = RESOLVER_TIMEOUT_MS_DEFAULT;
	config->attempts = RESOLVER_ATTEMPTS_DEFAULT;
	file = fopen("/etc/resolv.conf", "r");
	if (file == NULL)
		return EAI_AGAIN;

	/* Every line, the servers past the third included, so that options and search after them count. */
	overlong = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		length = strlen(line);

		/* A line too long for the buffer is not read, nor is its rest taken as a line. */
		if (overlong) {
			overlong = length == sizeof(line) - 1U && line[length - 1U] != '\n';
			continue;
		}
		if (length == sizeof(line) - 1U && line[length - 1U] != '\n') {
			overlong = 1;
			continue;
		}
		resolver_config_line(line, config);
	}
	fclose(file);

	/* Succeeded when it named a server. */
	return config->list_count != 0U ? 0 : EAI_AGAIN;
}

/*
 * Reads one line of resolv.conf: a server, the local domain, the search
 * list, or options.  '#' ends the line wherever it is; a line that starts
 * with ';' is a comment; any other keyword is not read.  The last of the
 * domain and search lines is the one that counts.
 */
static void
resolver_config_line(
	char *line,
	struct resolver_config *config)
{
	char *words[RESOLVER_CONF_WORDS];
	char *cursor;
	unsigned count;
	unsigned index;

	/* The words, up to a '#'. */
	cursor = strchr(line, '#');
	if (cursor != NULL)
		*cursor = '\0';
	count = 0;
	cursor = line;
	while (count < RESOLVER_CONF_WORDS) {
		while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n')
			cursor++;
		if (*cursor == '\0')
			break;
		words[count++] = cursor;
		while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' && *cursor != '\r' && *cursor != '\n')
			cursor++;
		if (*cursor != '\0')
			*cursor++ = '\0';
	}
	if (count == 0U || words[0][0] == ';')
		return;

	/* A server: the first three, IPv4 ones kept in both lists. */
	if (strcmp(words[0], "nameserver") == 0) {
		if (count < 2U || config->list_count >= DNS_MAX_NAMESERVERS)
			return;
		if (inet_aton(words[1], &config->servers[config->count])) {
			config->list[config->list_count].family = AF_INET;
			config->list[config->list_count].address = config->servers[config->count];
			config->list_count++;
			config->count++;
			return;
		}

		/* An IPv6 one, with the interface of a link-local address. */
		if (resolver_parse_server6(words[1], &config->list[config->list_count]))
			config->list_count++;
		return;
	}

	/* The local domain, or the search list: either replaces what came before. */
	if (strcmp(words[0], "domain") == 0 || strcmp(words[0], "search") == 0) {
		config->search_count = 0;
		for (index = 1; index < count; index++) {
			resolver_config_domain(words[index], config);
			if (words[0][0] == 'd')
				break;
		}
		return;
	}

	/* Options, added to those of earlier lines. */
	if (strcmp(words[0], "options") == 0) {
		for (index = 1; index < count; index++)
			resolver_config_option(words[index], config);
	}
}

/* Adds a domain to the search list: without its final dot, and not when it is empty, too long, or has an empty label. */
static void
resolver_config_domain(
	char *word,
	struct resolver_config *config)
{
	size_t length;

	length = strlen(word);
	if (length != 0U && word[length - 1U] == '.')
		word[--length] = '\0';
	if (length == 0U || length > RESOLVER_NAME_LENGTH - 1U || word[0] == '.' || strstr(word, "..") != NULL)
		return;
	if (config->search_count >= RESOLVER_SEARCH_MAX)
		return;
	memcpy(config->search[config->search_count++], word, length + 1U);
}

/* Reads one option: ndots:N, timeout:N (seconds), attempts:N, rotate.  Any other is not read. */
static void
resolver_config_option(
	const char *word,
	struct resolver_config *config)
{
	unsigned value;

	if (strcmp(word, "rotate") == 0) {
		config->rotate = 1;
		return;
	}
	if (resolver_option_number(word, "ndots:", &value)) {
		config->ndots = value > RESOLVER_NDOTS_MAX ? RESOLVER_NDOTS_MAX : value;
		return;
	}
	if (resolver_option_number(word, "timeout:", &value)) {
		if (value < 1U)
			value = 1U;
		if (value > RESOLVER_TIMEOUT_MAX)
			value = RESOLVER_TIMEOUT_MAX;
		config->timeout_ms = value * 1000U;
		return;
	}
	if (resolver_option_number(word, "attempts:", &value)) {
		if (value < 1U)
			value = 1U;
		if (value > RESOLVER_ATTEMPTS_MAX)
			value = RESOLVER_ATTEMPTS_MAX;
		config->attempts = value;
	}
}

/* Reads the number after an option's prefix: 1 with it (a large one held at 1000), 0 when the word is not that option. */
static int
resolver_option_number(
	const char *word,
	const char *prefix,
	unsigned *value)
{
	size_t length;

	length = strlen(prefix);
	if (strncmp(word, prefix, length) != 0)
		return 0;
	word += length;
	if (*word < '0' || *word > '9')
		return 0;
	*value = 0;
	for (; *word >= '0' && *word <= '9'; word++)
		if (*value < 1000U)
			*value = *value * 10U + (unsigned)(*word - '0');
	return *word == '\0';
}

/* The server asked first: the first one, or with the rotate option each in turn. */
static unsigned
resolver_first_server(
	const struct resolver_config *config)
{
	unsigned first;

	if (!config->rotate || config->list_count < 2U)
		return 0;
	pthread_mutex_lock(&resolver_counter_lock);
	first = resolver_rotation++ % config->list_count;
	pthread_mutex_unlock(&resolver_counter_lock);
	return first;
}

/* A server of resolv.conf as a socket address on a port. */
static socklen_t
resolver_server_address(
	const struct resolver_server *entry,
	uint16_t port,
	struct sockaddr_storage *address)
{
	struct sockaddr_in *inet;
	struct sockaddr_in6 *inet6;

	memset(address, 0, sizeof(*address));
	if (entry->family == AF_INET6) {
		inet6 = (struct sockaddr_in6 *)address;
		inet6->sin6_family = AF_INET6;
		inet6->sin6_port = htons(port);
		inet6->sin6_addr = entry->address6;
		inet6->sin6_scope_id = entry->scope;
		return sizeof(*inet6);
	}
	inet = (struct sockaddr_in *)address;
	inet->sin_family = AF_INET;
	inet->sin_port = htons(port);
	inet->sin_addr = entry->address;
	return sizeof(*inet);
}

/*
 * Implements the resolver query server operation.
 */
int
resolver_query_server(
	const char *name,
	uint16_t type,
	const struct in_addr *server_address,
	uint16_t port,
	struct resolver_result *result)
{
	struct sockaddr_in server;
	int function_result;

	/* The server's address. */
	if (server_address == NULL)
		return EAI_FAIL;
	memset(&server, 0, sizeof(server));
	server.sin_family = AF_INET;
	server.sin_port = htons(port);
	server.sin_addr = *server_address;

	/* Obtains the resolver query server depth result. */
	function_result = resolver_query_server_depth(NULL, name, type, (const struct sockaddr *)&server, sizeof(server), result, 0);

	/* Succeeded or not, the server that answered. */
	if (function_result == 0) {
		result->server = *server_address;
		result->port = port;
		result->server_family = AF_INET;
	}
	return function_result;
}

/*
 * Implements the resolver query operation.
 */
int
resolver_query(
	const char *name,
	uint16_t type,
	struct resolver_result *result)
{
	struct resolver_config config;
	struct sockaddr_storage server;
	const struct resolver_server *entry;
	socklen_t server_length;
	unsigned first;
	unsigned step;
	int error;

	error = resolver_load_config(&config);
	if (error != 0)
		return error;

	/* Each server in resolv.conf's order (with rotate, from the next one in turn), IPv4 or IPv6. */
	first = resolver_first_server(&config);
	for (step = 0; step < config.list_count; step++) {
		entry = &config.list[(first + step) % config.list_count];
		server_length = resolver_server_address(entry, 53U, &server);
		error = resolver_query_server_depth(&config, name, type, (const struct sockaddr *)&server, server_length, result, 0);

		/* An answer, or the name known not to be there, ends the search. */
		if (error == EAI_NONAME)
			return error;
		if (error != 0)
			continue;
		result->port = 53U;
		result->server_family = entry->family;
		if (entry->family == AF_INET6) {
			result->server6 = entry->address6;
			result->server6_scope = entry->scope;
		} else {
			result->server = entry->address;
		}
		return 0;
	}

	/* Returns the computed result. */
	return error;
}

/*
 * Finds the addresses of a node and the port of a service (POSIX): IPv4
 * (A) and IPv6 (AAAA) ones (ws130-p004), a numeric address of either
 * family (an IPv6 one with "%zone"), IPv4 ones as v4-mapped IPv6 ones for
 * AF_INET6 with AI_V4MAPPED, only the families the host can reach with
 * AI_ADDRCONFIG, and IPv6 before IPv4 only when the host has a source that
 * reaches the IPv6 destination (RFC 6724, resolver_inet6_preferred).
 */
int
getaddrinfo(
	const char *node,
	const char *service,
	const struct addrinfo *hints,
	struct addrinfo **output)
{
	struct gai_list list;
	uint16_t port;
	int family;
	int socktype;
	int protocol;
	int flags;
	int error;
	int configured;
	int have4;
	int have6;
	int reach4;
	int reach6;

	/* The hints. */
	if (output == NULL)
		return EAI_FAIL;
	*output = NULL;
	family = AF_UNSPEC;
	socktype = 0;
	protocol = 0;
	flags = 0;
	if (hints != NULL) {
		family = hints->ai_family;
		socktype = hints->ai_socktype;
		protocol = hints->ai_protocol;
		flags = hints->ai_flags;
	}

	/* The flags, the family and the socket type known. */
	if ((flags & ~GAI_FLAGS) != 0)
		return EAI_BADFLAGS;
	if (family != AF_UNSPEC && family != AF_INET && family != AF_INET6)
		return EAI_FAMILY;
	if (socktype != 0 &&
	    socktype != SOCK_DGRAM &&
	    socktype != SOCK_STREAM &&
	    socktype != SOCK_RAW)
		return EAI_SOCKTYPE;

	/* The service's port. */
	error = parse_service(service, socktype == SOCK_DGRAM ? "udp" : "tcp", &port);
	if (error != 0)
		return error;

	/* The addresses: none named, a numeric one, or the names' in the DNS. */
	memset(&list, 0, sizeof(list));
	configured = -1;
	have4 = 0;
	have6 = 0;
	if ((flags & AI_ADDRCONFIG) != 0 && node != NULL)
		configured = gai_configured(&have4, &have6);
	reach4 = configured == 0 ? have4 : 1;
	reach6 = configured == 0 ? have6 : 1;
	if (node == NULL) {
		gai_unnamed(&list, family, flags);
	} else {
		error = gai_numeric(node, family, flags, &list);
		if (error == EAI_NONAME && (flags & AI_NUMERICHOST) == 0)
			error = gai_hosts(node, family, flags, &list);
		if (error == EAI_NONAME && (flags & AI_NUMERICHOST) == 0)
			error = gai_lookup(node, family, flags, reach4, reach6, &list);
		if (error != 0)
			return error;
	}

	/* The families the host reaches, and IPv6 before IPv4 when the host reaches it. */
	if ((flags & AI_ADDRCONFIG) != 0 && node != NULL)
		gai_reachable_only(&list, configured, have4, have6);
	if (list.count == 0U)
		return EAI_NONAME;
	if (node != NULL)
		gai_order(&list);

	/* Succeeded: the list. */
	error = gai_build(&list, port, socktype, protocol, flags, output);
	return error;
}

/*
 * Implements the freeaddrinfo operation.
 */
void
freeaddrinfo(
	struct addrinfo *info)
{
	struct addrinfo *next;

	/* Continue while the operation condition remains true. */
	while (info != NULL) {
		next = info->ai_next;
		free(info->ai_addr);
		free(info->ai_canonname);
		free(info);
		info = next;
	}
}

/*
 * Implements the gai strerror operation.
 */
const char *
gai_strerror(
	int error)
{
	/* Dispatch the selected operation case. */
	switch (error) {
	case 0:
		/* Returns the computed result. */
		return "success";
	case EAI_AGAIN:
		/* Returns the computed result. */
		return "temporary failure in name resolution";
	case EAI_BADFLAGS:
		/* Returns the computed result. */
		return "invalid resolver flags";
	case EAI_FAIL:
		/* Returns the computed result. */
		return "name server failure";
	case EAI_FAMILY:
		/* Returns the computed result. */
		return "unsupported address family";
	case EAI_MEMORY:
		/* Returns the computed result. */
		return "out of memory";
	case EAI_NONAME:
		/* Returns the computed result. */
		return "name or service not known";
	case EAI_SERVICE:
		/* Returns the computed result. */
		return "unsupported service";
	case EAI_SOCKTYPE:
		/* Returns the computed result. */
		return "unsupported socket type";
	case EAI_OVERFLOW:
		/* Returns the computed result. */
		return "result buffer too small";
	case EAI_SYSTEM:
		/* Returns the computed result. */
		return "system error";
	default:
		/* Returns the computed result. */
		return "resolver error";
	}
}

/*
 * Names an address and its port (POSIX): an IPv4 or an IPv6 address
 * (ws130-p004; a link-local one with "%interface", or "%index" with
 * NI_NUMERICSCOPE), by its PTR record unless NI_NUMERICHOST.
 */
int
getnameinfo(
	const struct sockaddr *address,
	socklen_t length,
	char *host,
	socklen_t host_length,
	char *service,
	socklen_t service_length,
	int flags)
{
	const struct sockaddr_in *inet;
	const struct sockaddr_in6 *inet6;
	struct resolver_result result;
	const char *written;
	char buffer[254];
	uint16_t port;
	int needed;
	int error;

	/* The flags known, and an address of a family known. */
	if ((flags & ~GNI_FLAGS) != 0)
		return EAI_BADFLAGS;
	if (address == NULL)
		return EAI_FAMILY;
	inet = (const struct sockaddr_in *)address;
	inet6 = (const struct sockaddr_in6 *)address;
	if (address->sa_family == AF_INET && length >= sizeof(*inet)) {
		port = inet->sin_port;
	} else if (address->sa_family == AF_INET6 && length >= sizeof(*inet6)) {
		port = inet6->sin6_port;
	} else {
		return EAI_FAMILY;
	}

	/* The service: its name in /etc/services (udp's with NI_DGRAM, ws177-p044), else the port's number. */
	if (service != NULL && service_length != 0U) {
		error = gai_service_name(ntohs(port), flags, service, service_length);
		if (error != 0)
			return error;
	}

	/* No host asked for. */
	if (host == NULL || host_length == 0U)
		return 0;

	/* The name of its PTR record. */
	if ((flags & NI_NUMERICHOST) == 0) {
		if (address->sa_family == AF_INET6)
			error = resolver_inet6_ptr_name(inet6->sin6_addr.s6_addr, buffer, sizeof(buffer));
		else
			error = make_ptr_name(inet->sin_addr, buffer, sizeof(buffer));
		if (error == 0)
			error = resolver_query(buffer, DNS_TYPE_PTR, &result);
		if (error == 0) {
			/* Its first label alone with NI_NOFQDN (ws177-p044). */
			if ((flags & NI_NOFQDN) != 0)
				resolver_short_name(result.ptr_name);
			needed = (int)strlen(result.ptr_name);
			if ((socklen_t)needed + 1U > host_length)
				return EAI_OVERFLOW;
			strcpy(host, result.ptr_name);
			return 0;
		}

		/* Without a name, the number unless a name was required. */
		if ((flags & NI_NAMEREQD) != 0)
			return error;
	}

	/* Succeeded: the number. */
	if (address->sa_family == AF_INET6) {
		error = gni_numeric6(inet6, flags, host, host_length);
		return error;
	}
	written = inet_ntop(AF_INET, &inet->sin_addr, buffer, sizeof(buffer));
	if (written == NULL)
		return EAI_SYSTEM;
	needed = (int)strlen(buffer);
	if ((socklen_t)needed + 1U > host_length)
		return EAI_OVERFLOW;
	strcpy(host, buffer);
	return 0;
}

/*
 * Asks one server (an IPv4 or an IPv6 address, ws130-p004) over UDP, then
 * TCP when the answer was cut, and follows a CNAME for an address question
 * (A or AAAA) up to eight deep.
 */
static int
resolver_query_server_depth(
	const struct resolver_config *config,
	const char *name,
	uint16_t type,
	const struct sockaddr *server,
	socklen_t server_length,
	struct resolver_result *result,
	unsigned depth)
{
	struct resolver_question question;
	struct resolver_question *pending;

	/* The question, asked alone. */
	if (name == NULL || server == NULL || result == NULL)
		return EAI_FAIL;
	memset(&question, 0, sizeof(question));
	question.type = type;
	question.asked = 1;
	pending = &question;
	resolver_exchange(config, name, &pending, 1U, server, server_length);

	/* Its answer, through the alias of a CNAME-only one. */
	*result = question.result;
	return resolver_follow_alias(config, type, server, server_length, result, depth, question.error);
}

/*
 * Follows the alias of an address question (A or AAAA) answered with a
 * CNAME only, asking the same server, up to eight deep.  Returns the error
 * given when there is nothing to follow.
 */
static int
resolver_follow_alias(
	const struct resolver_config *config,
	uint16_t type,
	const struct sockaddr *server,
	socklen_t server_length,
	struct resolver_result *result,
	unsigned depth,
	int error)
{
	struct resolver_result target;
	char alias[254];
	uint32_t cname_ttl;

	/* Only an address question answered with a CNAME alone. */
	if (error != EAI_NONAME || (type != DNS_TYPE_A && type != DNS_TYPE_AAAA))
		return error;
	if (result->canonical[0] == '\0' || depth >= 8U)
		return error;
	cname_ttl = result->ttl;
	strncpy(alias, result->canonical, sizeof(alias) - 1U);
	alias[sizeof(alias) - 1U] = '\0';
	error = resolver_query_server_depth(config, alias, type, server, server_length, &target, depth + 1U);
	if (error != 0)
		return error;

	/* The alias's answer, the alias first in its chain, the shorter time to live. */
	*result = target;
	if (result->canonical[0] == '\0')
		strncpy(result->canonical, alias, sizeof(result->canonical) - 1U);
	if (result->cname_count < 8U) {
		memmove(result->cname_chain + 1, result->cname_chain, result->cname_count * sizeof(result->cname_chain[0]));
		strncpy(result->cname_chain[0], alias, 253U);
		result->cname_count++;
	}
	if (cname_ttl != 0 && (result->ttl == 0 || cname_ttl < result->ttl))
		result->ttl = cname_ttl;
	return 0;
}

/* The monotonic clock in milliseconds, for the waits of the resolver. */
int64_t
resolver_now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/*
 * Asks one server one or two questions over UDP on one socket, then TCP
 * for each answer that was cut.  A datagram that is not the server's
 * answer to a question still open is dropped and the wait goes on.
 */
static void
resolver_exchange(
	const struct resolver_config *config,
	const char *name,
	struct resolver_question **pending,
	unsigned count,
	const struct sockaddr *server,
	socklen_t server_length)
{
	struct resolver_question *question;
	struct sockaddr_storage source;
	struct pollfd poller;
	uint8_t query[2][512];
	uint8_t response[512];
	size_t length[2];
	uint16_t id[2];
	int answered[2];
	int sent_now[2];
	int truncated[2];
	int64_t deadline;
	int64_t remaining;
	socklen_t source_length;
	ssize_t received;
	unsigned index;
	unsigned open;
	unsigned sent;
	unsigned attempt;
	unsigned attempts;
	unsigned wait_ms;
	int descriptor;
	int ready;

	/* The tries and the wait of each: resolv.conf's options, or the defaults for a server named by the caller. */
	attempts = config != NULL ? config->attempts : RESOLVER_ATTEMPTS_DEFAULT;
	wait_ms = config != NULL ? config->timeout_ms : RESOLVER_TIMEOUT_MS_DEFAULT;

	/* The questions. */
	if (count > 2U)
		count = 2U;
	for (index = 0; index < count; index++) {
		question = pending[index];
		memset(&question->result, 0, sizeof(question->result));
		answered[index] = 0;
		truncated[index] = 0;
		id[index] = query_id(name);
		while (index == 1U && id[1] == id[0])
			id[1] = query_id(name);
		question->error = resolver_dns_build_query(query[index], sizeof(query[index]), id[index], name, question->type, &length[index]);
		if (question->error != 0)
			answered[index] = 1;
	}

	/* Each try on a new socket. */
	for (attempt = 0; attempt < attempts; attempt++) {
		open = 0;
		for (index = 0; index < count; index++)
			if (!answered[index])
				open++;
		if (open == 0U)
			break;
		descriptor = socket(server->sa_family, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
		if (descriptor < 0) {
			for (index = 0; index < count; index++) {
				if (!answered[index]) {
					pending[index]->error = EAI_SYSTEM;
					answered[index] = 1;
				}
			}
			break;
		}

		/* The open questions out. */
		sent = 0;
		for (index = 0; index < count; index++) {
			sent_now[index] = 0;
			if (answered[index])
				continue;
			if (sendto(descriptor, query[index], length[index], 0, server, server_length) >= 0) {
				sent_now[index] = 1;
				sent++;
			}
		}
		if (sent == 0U) {
			close(descriptor);
			continue;
		}
		open = sent;

		/* The answers, until each open one is in or the wait is over. */
		deadline = resolver_now_ms() + (int64_t)wait_ms;
		while (open != 0U) {
			remaining = deadline - resolver_now_ms();
			if (remaining <= 0)
				break;
			poller.fd = descriptor;
			poller.events = POLLIN;
			poller.revents = 0;
			ready = poll(&poller, 1, (int)remaining);
			if (ready < 0 && errno == EINTR)
				continue;
			if (ready <= 0)
				break;
			source_length = sizeof(source);
			memset(&source, 0, sizeof(source));
			received = recvfrom(descriptor, response, sizeof(response), MSG_DONTWAIT, (struct sockaddr *)&source, &source_length);
			if (received < 0 && (errno == EAGAIN || errno == EINTR))
				continue;
			if (received < 0)
				break;

			/* Only the server's answer to an open question. */
			if (!resolver_same_peer(server, &source))
				continue;
			for (index = 0; index < count; index++) {
				if (answered[index] || !sent_now[index])
					continue;
				if (resolver_dns_matches(response, (size_t)received, id[index], name, pending[index]->type))
					break;
			}
			if (index == count)
				continue;
			question = pending[index];
			question->error = resolver_dns_parse(response, (size_t)received, id[index], name, question->type, &question->result, &truncated[index]);
			answered[index] = 1;
			open--;
		}
		close(descriptor);
	}

	/* No answer, or one cut: over TCP. */
	for (index = 0; index < count; index++) {
		question = pending[index];
		if (!answered[index]) {
			question->error = EAI_AGAIN;
			continue;
		}
		if (!truncated[index])
			continue;
		memset(&question->result, 0, sizeof(question->result));
		question->error = tcp_query(server, server_length, query[index], length[index], id[index], name, question->type, wait_ms, &question->result);
	}
}

/*
 * Asks the servers of resolv.conf in turn the questions asked: each
 * question goes on to the next server until one answers it or says the
 * name has no such record.
 */
static void
resolver_query_both(
	const struct resolver_config *config,
	const char *name,
	struct resolver_question *questions,
	unsigned count)
{
	struct resolver_question *pending[2];
	struct sockaddr_storage server;
	const struct resolver_server *entry;
	socklen_t server_length;
	unsigned index;
	unsigned first;
	unsigned step;
	unsigned open;

	/* No answer yet. */
	for (index = 0; index < count; index++) {
		questions[index].done = 0;
		questions[index].error = EAI_AGAIN;
	}

	/* Each server (with rotate, from the next one in turn), with the questions still open. */
	first = resolver_first_server(config);
	for (step = 0; step < config->list_count; step++) {
		open = 0;
		for (index = 0; index < count && open < 2U; index++)
			if (questions[index].asked && !questions[index].done)
				pending[open++] = &questions[index];
		if (open == 0U)
			return;
		entry = &config->list[(first + step) % config->list_count];
		server_length = resolver_server_address(entry, 53U, &server);
		resolver_exchange(config, name, pending, open, (const struct sockaddr *)&server, server_length);

		/* Each answered one ends; the alias of a CNAME-only answer followed. */
		for (index = 0; index < open; index++) {
			pending[index]->error = resolver_follow_alias(config, pending[index]->type, (const struct sockaddr *)&server, server_length, &pending[index]->result, 0, pending[index]->error);
			if (pending[index]->error != 0 && pending[index]->error != EAI_NONAME)
				continue;
			pending[index]->done = 1;
			if (pending[index]->error != 0)
				continue;
			pending[index]->result.port = 53U;
			pending[index]->result.server_family = entry->family;
			if (entry->family == AF_INET6) {
				pending[index]->result.server6 = entry->address6;
				pending[index]->result.server6_scope = entry->scope;
			} else {
				pending[index]->result.server = entry->address;
			}
		}
	}
}

/* Asks an IPv6 server (the interface of a link-local one in scope) (ws130-p004). */
int
resolver_query_server6(
	const char *name,
	uint16_t type,
	const struct in6_addr *address,
	uint32_t scope,
	uint16_t port,
	struct resolver_result *result)
{
	struct sockaddr_in6 server;
	int error;

	/* The server's address. */
	memset(&server, 0, sizeof(server));
	server.sin6_family = AF_INET6;
	server.sin6_port = htons(port);
	server.sin6_addr = *address;
	server.sin6_scope_id = scope;

	/* The question. */
	error = resolver_query_server_depth(NULL, name, type, (const struct sockaddr *)&server, sizeof(server), result, 0);
	if (error != 0)
		return error;

	/* Succeeded: the server that answered (ws177-p044). */
	result->server_family = AF_INET6;
	result->server6 = *address;
	result->server6_scope = scope;
	result->port = port;
	return 0;
}

/* Tells whether an answer came from the server asked: its family, address and port (ws130-p004). */
static int
resolver_same_peer(
	const struct sockaddr *server,
	const struct sockaddr_storage *source)
{
	const struct sockaddr_in *server4;
	const struct sockaddr_in *source4;
	const struct sockaddr_in6 *server6;
	const struct sockaddr_in6 *source6;
	int match;

	/* The same family. */
	if (source->ss_family != server->sa_family)
		return 0;

	/* IPv4: the address and the port. */
	if (server->sa_family == AF_INET) {
		server4 = (const struct sockaddr_in *)server;
		source4 = (const struct sockaddr_in *)source;
		if (source4->sin_addr.s_addr != server4->sin_addr.s_addr)
			return 0;
		return source4->sin_port == server4->sin_port;
	}

	/* IPv6: the address and the port. */
	server6 = (const struct sockaddr_in6 *)server;
	source6 = (const struct sockaddr_in6 *)source;
	match = memcmp(&source6->sin6_addr, &server6->sin6_addr, sizeof(server6->sin6_addr));
	if (match != 0)
		return 0;
	return source6->sin6_port == server6->sin6_port;
}

/*
 * Reads an IPv6 name server of resolv.conf, "fe80::1%ue0" (an interface's
 * name or number after the address of a link-local one) (ws130-p004).
 * Returns 1 when it is one.
 */
int
resolver_parse_server6(
	char *text,
	struct resolver_server *server)
{
	char *zone;
	char *end;
	unsigned long number;
	int ok;

	/* The zone after the address. */
	zone = strchr(text, '%');
	if (zone != NULL)
		*zone++ = '\0';

	/* The address. */
	memset(server, 0, sizeof(*server));
	ok = inet_pton(AF_INET6, text, &server->address6);
	if (!ok)
		return 0;
	server->family = AF_INET6;

	/* The zone: a number, or an interface's name. */
	if (zone == NULL)
		return 1;
	number = strtoul(zone, &end, 10);
	if (*zone != '\0' && *end == '\0') {
		server->scope = (uint32_t)number;
		return 1;
	}
	server->scope = if_nametoindex(zone);

	/* Succeeded when the interface is there. */
	return server->scope != 0U;
}

/* Adds an IPv4 address to the list, as a v4-mapped IPv6 one when mapped; a full list drops it. */
static void
gai_add4(
	struct gai_list *list,
	struct in_addr address,
	int mapped)
{
	struct gai_address *item;

	/* A full list. */
	if (list->count == GAI_ADDRESSES)
		return;

	/* As it is. */
	item = &list->items[list->count++];
	memset(item, 0, sizeof(*item));
	if (!mapped) {
		item->family = AF_INET;
		item->address = address;
		return;
	}

	/* Succeeded: as ::ffff:a.b.c.d. */
	item->family = AF_INET6;
	item->address6.s6_addr[10] = 0xff;
	item->address6.s6_addr[11] = 0xff;
	memcpy(&item->address6.s6_addr[12], &address.s_addr, 4U);
}

/* Adds an IPv6 address with its scope to the list; a full list drops it. */
static void
gai_add6(
	struct gai_list *list,
	const struct in6_addr *address,
	uint32_t scope)
{
	struct gai_address *item;

	/* A full list. */
	if (list->count == GAI_ADDRESSES)
		return;

	/* Succeeded: added. */
	item = &list->items[list->count++];
	memset(item, 0, sizeof(*item));
	item->family = AF_INET6;
	item->address6 = *address;
	item->scope = scope;
}

/* The addresses of no node: any (AI_PASSIVE) or the loopback, IPv4 first for AF_UNSPEC. */
static void
gai_unnamed(
	struct gai_list *list,
	int family,
	int flags)
{
	struct in_addr address;
	struct in6_addr address6;

	/* IPv4's. */
	address.s_addr = htonl(0x7f000001U);
	if ((flags & AI_PASSIVE) != 0)
		address.s_addr = htonl(INADDR_ANY);
	if (family != AF_INET6)
		gai_add4(list, address, 0);

	/* And IPv6's. */
	address6 = in6addr_loopback;
	if ((flags & AI_PASSIVE) != 0)
		address6 = in6addr_any;
	if (family != AF_INET)
		gai_add6(list, &address6, 0);
}

/*
 * A numeric node: an IPv4 address (a v4-mapped IPv6 one for AF_INET6 with
 * AI_V4MAPPED), or an IPv6 one with "%zone" (an interface's name or
 * number).  Returns 0, EAI_NONAME when the node is not numeric, or
 * EAI_ADDRFAMILY when its family is not the one asked for.
 */
static int
gai_numeric(
	const char *node,
	int family,
	int flags,
	struct gai_list *list)
{
	struct in_addr address;
	struct in6_addr address6;
	char text[INET6_ADDRSTRLEN + IF_NAMESIZE + 2];
	char *zone;
	char *end;
	unsigned long number;
	uint32_t scope;
	size_t length;
	int ok;

	/* An IPv4 address. */
	ok = inet_aton(node, &address);
	if (ok) {
		if (family == AF_INET6 && (flags & AI_V4MAPPED) == 0)
			return EAI_ADDRFAMILY;
		gai_add4(list, address, family == AF_INET6);
		strncpy(list->canonical, node, sizeof(list->canonical) - 1U);
		return 0;
	}

	/* An IPv6 address, its zone apart. */
	length = strlen(node);
	if (length >= sizeof(text))
		return EAI_NONAME;
	memcpy(text, node, length + 1U);
	zone = strchr(text, '%');
	if (zone != NULL)
		*zone++ = '\0';
	ok = inet_pton(AF_INET6, text, &address6);
	if (ok != 1)
		return EAI_NONAME;
	if (family == AF_INET)
		return EAI_ADDRFAMILY;

	/* The zone: a number, or an interface's name. */
	scope = 0;
	if (zone != NULL) {
		number = strtoul(zone, &end, 10);
		scope = (uint32_t)number;
		if (*zone == '\0' || *end != '\0')
			scope = if_nametoindex(zone);
		if (scope == 0U)
			return EAI_NONAME;
	}

	/* Succeeded: the address. */
	gai_add6(list, &address6, scope);
	strncpy(list->canonical, node, sizeof(list->canonical) - 1U);
	return 0;
}

/*
 * Looks a name up in /etc/hosts, before the DNS: every line that names it,
 * IPv6 ones unless AF_INET, IPv4 ones unless AF_INET6 (for AF_INET6 with
 * AI_V4MAPPED as v4-mapped ones, when there is no IPv6 one or with
 * AI_ALL), in the file's order.  The canonical name is the first matching
 * line's.  Returns 0 when one was found, or EAI_NONAME.
 */
static int
gai_hosts(
	const char *node,
	int family,
	int flags,
	struct gai_list *list)
{
	struct resolver_hosts_entry entry;
	struct in_addr address;
	struct in6_addr address6;
	char line[512];
	FILE *file;
	unsigned v4;
	unsigned v6;
	unsigned pass;
	int mapped;
	int named;

	/* The file. */
	file = fopen("/etc/hosts", "r");
	if (file == NULL)
		return EAI_NONAME;

	/* Two passes: IPv6 lines, then IPv4 ones (mapped for AF_INET6 when allowed). */
	v4 = 0;
	v6 = 0;
	mapped = family == AF_INET6;
	for (pass = 0; pass < 2U; pass++) {
		if (pass == 0U && family == AF_INET)
			continue;
		if (pass == 1U && mapped && ((flags & AI_V4MAPPED) == 0 || (v6 != 0U && (flags & AI_ALL) == 0)))
			continue;
		rewind(file);
		while (fgets(line, sizeof(line), file) != NULL) {
			named = resolver_hosts_line(line, node, &entry);
			if (!named || entry.family != (pass == 0U ? AF_INET6 : AF_INET))
				continue;
			if (list->canonical[0] == '\0')
				strncpy(list->canonical, entry.canonical, sizeof(list->canonical) - 1U);
			if (pass == 0U) {
				memcpy(address6.s6_addr, entry.address, sizeof(address6.s6_addr));
				gai_add6(list, &address6, 0);
				v6++;
			} else {
				memcpy(&address.s_addr, entry.address, sizeof(address.s_addr));
				gai_add4(list, address, mapped);
				v4++;
			}
		}
	}
	fclose(file);

	/* Succeeded when the file named it. */
	if (v4 + v6 == 0U)
		return EAI_NONAME;
	return 0;
}

/*
 * Asks the DNS for a node's addresses under each name the search list
 * makes of it (resolver_search_names), in turn: the first name with an
 * address ends it, a name with none (NXDOMAIN or no such record) goes on
 * to the next, and any other error ends it with that error.
 */
static int
gai_lookup(
	const char *node,
	int family,
	int flags,
	int reach4,
	int reach6,
	struct gai_list *list)
{
	struct resolver_config config;
	char names[RESOLVER_SEARCH_MAX + 1U][RESOLVER_NAME_LENGTH];
	const char *domains[RESOLVER_SEARCH_MAX];
	unsigned count;
	unsigned index;
	int error;

	/* The servers, the search list and ndots. */
	error = resolver_load_config(&config);
	if (error != 0)
		return error;
	for (index = 0; index < config.search_count; index++)
		domains[index] = config.search[index];
	error = resolver_search_names(node, config.ndots, domains, config.search_count, names, RESOLVER_SEARCH_MAX + 1U, &count);
	if (error != 0)
		return error;

	/* Each name until one has an address. */
	error = EAI_NONAME;
	for (index = 0; index < count; index++) {
		list->count = 0;
		list->canonical[0] = '\0';
		error = gai_lookup_name(&config, names[index], family, flags, reach4, reach6, list);
		if (error != EAI_NONAME)
			return error;
	}
	return error;
}

/*
 * Asks the DNS for a name's addresses: A unless AF_INET6, AAAA unless
 * AF_INET, and for AF_INET6 with AI_V4MAPPED the A records as v4-mapped
 * ones when there is no AAAA (or with AI_ALL too).  Returns 0 when one was
 * found, or the error of the last question.
 */
static int
gai_lookup_name(
	const struct resolver_config *config,
	const char *node,
	int family,
	int flags,
	int reach4,
	int reach6,
	struct gai_list *list)
{
	struct resolver_question questions[2];
	unsigned index;
	int mapped;
	int use4;
	int error4;
	int error6;

	mapped = family == AF_INET6;
	memset(questions, 0, sizeof(questions));
	questions[0].type = DNS_TYPE_AAAA;
	questions[0].asked = family != AF_INET && reach6;
	questions[1].type = DNS_TYPE_A;
	questions[1].asked = (!mapped || (flags & AI_V4MAPPED) != 0) && (mapped ? reach6 : reach4);
	if (!questions[0].asked && !questions[1].asked)
		return EAI_NONAME;
	resolver_query_both(config, node, questions, 2U);
	error6 = questions[0].asked ? questions[0].error : EAI_NONAME;
	if (error6 == 0) {
		for (index = 0; index < questions[0].result.address6_count; index++)
			gai_add6(list, &questions[0].result.addresses6[index], 0);
		strncpy(list->canonical, questions[0].result.canonical, sizeof(list->canonical) - 1U);
	}
	use4 = questions[1].asked && (!mapped || error6 != 0 || (flags & AI_ALL) != 0);
	error4 = use4 ? questions[1].error : EAI_NONAME;
	if (error4 == 0) {
		for (index = 0; index < questions[1].result.address_count; index++)
			gai_add4(list, questions[1].result.addresses[index], mapped);
		if (list->canonical[0] == '\0')
			strncpy(list->canonical, questions[1].result.canonical, sizeof(list->canonical) - 1U);
	}

	/* No address of either. */
	if (list->count == 0U) {
		if (error4 != EAI_NONAME)
			return error4;
		return error6;
	}

	/* Succeeded: the canonical name, the node's own without a CNAME. */
	if (list->canonical[0] == '\0')
		strncpy(list->canonical, node, sizeof(list->canonical) - 1U);
	return 0;
}

/*
 * Finds the source the host would send from to an address (a UDP socket
 * connected to it, no packet sent): 1 with it, 0 when the host has no way
 * there.
 */
static int
gai_source(
	const struct gai_address *item,
	struct sockaddr_storage *source)
{
	struct sockaddr_in destination;
	struct sockaddr_in6 destination6;
	socklen_t length;
	int descriptor;
	int status;

	/* A socket of the address's family. */
	descriptor = socket(item->family, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
	if (descriptor < 0)
		return 0;

	/* Connected to the address (any port: nothing is sent). */
	memset(&destination, 0, sizeof(destination));
	memset(&destination6, 0, sizeof(destination6));
	if (item->family == AF_INET6) {
		destination6.sin6_family = AF_INET6;
		destination6.sin6_port = htons(53U);
		destination6.sin6_addr = item->address6;
		destination6.sin6_scope_id = item->scope;
		status = connect(descriptor, (const struct sockaddr *)&destination6, sizeof(destination6));
	} else {
		destination.sin_family = AF_INET;
		destination.sin_port = htons(53U);
		destination.sin_addr = item->address;
		status = connect(descriptor, (const struct sockaddr *)&destination, sizeof(destination));
	}

	/* The source it chose. */
	length = sizeof(*source);
	memset(source, 0, sizeof(*source));
	if (status == 0)
		status = getsockname(descriptor, (struct sockaddr *)source, &length);
	close(descriptor);

	/* Succeeded when it was connected. */
	return status == 0;
}

/* Keeps only the addresses of the families the host can send to (AI_ADDRCONFIG). */
static void
gai_reachable_only(
	struct gai_list *list,
	int configured,
	int have4,
	int have6)
{
	struct sockaddr_storage source;
	unsigned index;
	unsigned kept;
	int reach4;
	int reach6;
	int tried4;
	int tried6;
	int reach;

	/*
	 * Each family kept when an interface has an address of it that is
	 * not loopback's (RFC 3493, ws177-p044); only when the interfaces
	 * cannot be read, each judged by whether its first address can be
	 * reached.
	 */
	reach4 = 0;
	reach6 = 0;
	tried4 = 0;
	tried6 = 0;
	if (configured == 0) {
		reach4 = have4;
		reach6 = have6;
		tried4 = 1;
		tried6 = 1;
	}

	/* Each address, its family judged once. */
	kept = 0;
	for (index = 0; index < list->count; index++) {
		if (list->items[index].family == AF_INET6 && !tried6) {
			reach6 = gai_source(&list->items[index], &source);
			tried6 = 1;
		}
		if (list->items[index].family == AF_INET && !tried4) {
			reach4 = gai_source(&list->items[index], &source);
			tried4 = 1;
		}

		/* Kept when its family is reached. */
		reach = reach4;
		if (list->items[index].family == AF_INET6)
			reach = reach6;
		if (!reach)
			continue;
		list->items[kept++] = list->items[index];
	}

	/* The list without the others. */
	list->count = kept;
}

/*
 * Tells which families have an address on an interface that counts for
 * AI_ADDRCONFIG (resolver_usable4, resolver_usable6): every interface
 * (SIOCGIFCONF), its IPv4 address (SIOCGIFADDR) and its IPv6 ones
 * (SIOCGIFADDRS_IN6).  Returns 0, or -1 when the interfaces cannot be read.
 */
static int
gai_configured(
	int *have4,
	int *have6)
{
	struct ifreq names[32];
	struct ifreq request;
	struct ifconf list;
	struct in6_ifaddrs addresses;
	const struct sockaddr_in *inet;
	const struct in6_ifaddr_entry *entry;
	unsigned count;
	unsigned index;
	unsigned at;
	int descriptor;
	int status;
	int settled;
	int usable;

	/* A socket to ask on, and the interfaces' names. */
	*have4 = 0;
	*have6 = 0;
	descriptor = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (descriptor < 0)
		return -1;
	memset(&list, 0, sizeof(list));
	memset(names, 0, sizeof(names));
	list.ifc_len = (uint32_t)sizeof(names);
	list.ifc_buf = (uint64_t)(uintptr_t)names;
	status = ioctl(descriptor, SIOCGIFCONF, &list);
	if (status != 0) {
		close(descriptor);
		return -1;
	}

	/* How many names came. */
	count = list.ifc_len / (uint32_t)sizeof(names[0]);

	/* Each interface's addresses. */
	for (index = 0; index < count; index++) {
		/* Its IPv4 address. */
		memset(&request, 0, sizeof(request));
		memcpy(request.ifr_name, names[index].ifr_name, sizeof(request.ifr_name));
		status = ioctl(descriptor, SIOCGIFADDR, &request);
		if (status == 0) {
			inet = (const struct sockaddr_in *)(const void *)&request.ifr_addr;
			usable = resolver_usable4(ntohl(inet->sin_addr.s_addr));
			if (usable)
				*have4 = 1;
		}

		/* Its IPv6 ones (none: IPv6 off there). */
		memset(&addresses, 0, sizeof(addresses));
		memcpy(addresses.ifa_name, names[index].ifr_name, sizeof(addresses.ifa_name));
		status = ioctl(descriptor, SIOCGIFADDRS_IN6, &addresses);
		if (status != 0)
			continue;
		for (at = 0; at < addresses.ifa_count && at < IN6_IFADDRS_MAX; at++) {
			entry = &addresses.ifa_list[at];
			settled = 1;
			if ((entry->ife_flags & (IN6_IFF_TENTATIVE | IN6_IFF_DUPLICATED)) != 0U)
				settled = 0;
			usable = resolver_usable6(entry->ife_addr.s6_addr, settled);
			if (usable)
				*have6 = 1;
		}
	}

	/* Succeeded: the families found. */
	close(descriptor);
	return 0;
}

/*
 * Writes a port's service: its name in /etc/services for the protocol
 * (udp with NI_DGRAM, tcp otherwise) unless NI_NUMERICSERV, else its
 * number.  Returns 0 or EAI_OVERFLOW.
 */
static int
gai_service_name(
	uint16_t port,
	int flags,
	char *service,
	socklen_t service_length)
{
	const struct servent *entry;
	const char *protocol;
	int needed;

	/* Its name, unless the number was asked for. */
	entry = NULL;
	if ((flags & NI_NUMERICSERV) == 0) {
		protocol = "tcp";
		if ((flags & NI_DGRAM) != 0)
			protocol = "udp";
		entry = getservbyport((int)htons(port), protocol);
	}

	/* The name found, or the number. */
	if (entry != NULL && entry->s_name != NULL) {
		needed = snprintf(service, service_length, "%s", entry->s_name);
	} else {
		needed = snprintf(service, service_length, "%u", (unsigned)port);
	}

	/* Refuses a field too short for it. */
	if (needed < 0 || (socklen_t)needed >= service_length)
		return EAI_OVERFLOW;

	/* Succeeded: written. */
	return 0;
}

/*
 * Puts the IPv6 addresses before the IPv4 ones when the host has a source
 * that reaches the first IPv6 one (RFC 6724, resolver_inet6_preferred),
 * after them otherwise; each family keeps its order.
 */
static void
gai_order(
	struct gai_list *list)
{
	struct gai_address sorted[GAI_ADDRESSES];
	struct sockaddr_storage source;
	const struct sockaddr_in6 *source6;
	unsigned index;
	unsigned count;
	int first6;
	int have4;
	int have6;
	int pass;
	int found;
	int preferred;
	int family;

	/* Both families there, the first IPv6 one. */
	have4 = 0;
	have6 = 0;
	first6 = -1;
	for (index = 0; index < list->count; index++) {
		if (list->items[index].family == AF_INET)
			have4 = 1;
		if (list->items[index].family == AF_INET6 && first6 < 0)
			first6 = (int)index;
	}
	have6 = first6 >= 0;
	if (!have4 || !have6)
		return;

	/* Whether its source reaches it. */
	found = gai_source(&list->items[first6], &source);
	preferred = 0;
	if (found && source.ss_family == AF_INET6) {
		source6 = (const struct sockaddr_in6 *)&source;
		preferred = resolver_inet6_preferred(list->items[first6].address6.s6_addr, source6->sin6_addr.s6_addr);
	}

	/* The preferred family first, each in its order. */
	count = 0;
	for (pass = 0; pass < 2; pass++) {
		family = AF_INET;
		if ((pass == 0) == (preferred != 0))
			family = AF_INET6;
		for (index = 0; index < list->count; index++) {
			if (list->items[index].family == family)
				sorted[count++] = list->items[index];
		}
	}

	/* Succeeded: the new order. */
	memcpy(list->items, sorted, count * sizeof(sorted[0]));
}

/* Makes the addrinfo records of the list; 0, or EAI_MEMORY. */
static int
gai_build(
	const struct gai_list *list,
	uint16_t port,
	int socktype,
	int protocol,
	int flags,
	struct addrinfo **output)
{
	const struct gai_address *source;
	struct sockaddr_in *address;
	struct sockaddr_in6 *address6;
	struct addrinfo *head;
	struct addrinfo **tail;
	struct addrinfo *item;
	unsigned index;

	/* Each address. */
	head = NULL;
	tail = &head;
	for (index = 0; index < list->count; index++) {
		source = &list->items[index];
		item = calloc(1, sizeof(*item));
		if (item == NULL) {
			freeaddrinfo(head);
			return EAI_MEMORY;
		}
		*tail = item;
		tail = &item->ai_next;

		/* Its socket's address, IPv6 or IPv4. */
		if (source->family == AF_INET6) {
			address6 = calloc(1, sizeof(*address6));
			if (address6 == NULL) {
				freeaddrinfo(head);
				return EAI_MEMORY;
			}
			address6->sin6_family = AF_INET6;
			address6->sin6_port = htons(port);
			address6->sin6_addr = source->address6;
			address6->sin6_scope_id = source->scope;
			item->ai_addrlen = sizeof(*address6);
			item->ai_addr = (struct sockaddr *)address6;
		} else {
			address = calloc(1, sizeof(*address));
			if (address == NULL) {
				freeaddrinfo(head);
				return EAI_MEMORY;
			}
			address->sin_family = AF_INET;
			address->sin_port = htons(port);
			address->sin_addr = source->address;
			item->ai_addrlen = sizeof(*address);
			item->ai_addr = (struct sockaddr *)address;
		}

		/* What every record carries; the canonical name on the first. */
		item->ai_flags = flags;
		item->ai_family = source->family;
		item->ai_socktype = socktype;
		item->ai_protocol = protocol;
		if ((flags & AI_CANONNAME) != 0 && index == 0)
			item->ai_canonname = strdup(list->canonical);
	}

	/* Succeeded: the records. */
	*output = head;
	return 0;
}

/* Writes an IPv6 address as a number, a link-local one's zone after "%" (its interface's name, or its number with NI_NUMERICSCOPE). */
static int
gni_numeric6(
	const struct sockaddr_in6 *inet6,
	int flags,
	char *host,
	socklen_t host_length)
{
	char text[INET6_ADDRSTRLEN + IF_NAMESIZE + 2];
	char zone[IF_NAMESIZE];
	const char *written;
	char *named;
	size_t length;
	int link;

	/* The address. */
	written = inet_ntop(AF_INET6, &inet6->sin6_addr, text, sizeof(text));
	if (written == NULL)
		return EAI_SYSTEM;

	/* A link-local one's zone. */
	link = IN6_IS_ADDR_LINKLOCAL(&inet6->sin6_addr);
	if (link && inet6->sin6_scope_id != 0U) {
		named = NULL;
		if ((flags & NI_NUMERICSCOPE) == 0)
			named = if_indextoname(inet6->sin6_scope_id, zone);
		length = strlen(text);
		if (named != NULL)
			(void)snprintf(text + length, sizeof(text) - length, "%%%s", zone);
		else
			(void)snprintf(text + length, sizeof(text) - length, "%%%u", (unsigned)inet6->sin6_scope_id);
	}

	/* Succeeded when it fits. */
	length = strlen(text);
	if (length + 1U > host_length)
		return EAI_OVERFLOW;
	memcpy(host, text, length + 1U);
	return 0;
}

/* Supports the query id operation. */
static uint16_t
query_id(
	const char *name)
{
	struct timespec now;
	uint32_t hash;

	(void)pthread_mutex_lock(&resolver_counter_lock);
	if (__atomic_exchange_n(&resolver_fork_reseed, 0U, __ATOMIC_ACQ_REL) != 0U)
		resolver_counter ^= (uint32_t)getpid() * 2654435761U;
	hash = ++resolver_counter;
	(void)pthread_mutex_unlock(&resolver_counter_lock);

	/* Continue while the operation condition remains true. */
	while (*name != '\0')
		hash = hash * 33U ^ (uint8_t)*name++;

	/* Handles a failed clock gettime operation. */
	if (clock_gettime(CLOCK_MONOTONIC, &now) == 0)
		hash ^= (uint32_t)now.tv_nsec ^ (uint32_t)now.tv_sec;

	/* Returns the computed result. */
	return (uint16_t)(hash ^ hash >> 16);
}

/*
 * Asks one server one question over TCP, all of it within wait_ms: a server
 * that takes the connection and does not answer is given up at that time.
 */
static int
tcp_query(
	const struct sockaddr *server,
	socklen_t server_length,
	const uint8_t *query,
	size_t query_length,
	uint16_t id,
	const char *name,
	uint16_t type,
	unsigned wait_ms,
	struct resolver_result *result)
{
	uint8_t request[514], response[2048];
	ssize_t length;
	int error, truncated;

	/* The question after its length. */
	if (query_length > sizeof(request) - 2U)
		return EAI_FAIL;
	request[0] = (uint8_t)(query_length >> 8);
	request[1] = (uint8_t)query_length;
	memcpy(request + 2, query, query_length);

	/* No answer in time is the server's failure; an answer too large to hold is the answer's. */
	length = resolver_stream_exchange(server, server_length, request, query_length + 2U, response, sizeof(response), wait_ms);
	if (length == -2)
		return EAI_FAIL;
	if (length < 0)
		return EAI_AGAIN;
	error = resolver_dns_parse(response, (size_t)length, id, name, type, result, &truncated);

	/* Returns the computed result. */
	return truncated ? EAI_FAIL : error;
}

/*
 * Sends a question that carries its length before it (framed) to a server
 * over TCP and reads the answer that comes back the same way, into answer.
 * The connection, the sending and the reading together have wait_ms.
 * Returns the answer's length; -2 for an answer longer than capacity; -1
 * when there is no answer (no connection, the connection closed, an error,
 * or the time over).  On -1 and -2, answer may hold part of what came.
 */
ssize_t
resolver_stream_exchange(
	const struct sockaddr *server,
	socklen_t server_length,
	const uint8_t *framed,
	size_t framed_length,
	uint8_t *answer,
	size_t capacity,
	unsigned wait_ms)
{
	ssize_t length;
	int descriptor;

	if (server == NULL || framed == NULL || framed_length < 3U || answer == NULL)
		return -1;
	descriptor = socket(server->sa_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
	if (descriptor < 0)
		return -1;
	length = resolver_stream_talk(descriptor, server, server_length, framed, framed_length, answer, capacity, resolver_now_ms() + (int64_t)wait_ms);
	close(descriptor);

	/* Returns the computed result. */
	return length;
}

/* The exchange of resolver_stream_exchange on a socket that does not block, until the deadline. */
static ssize_t
resolver_stream_talk(
	int descriptor,
	const struct sockaddr *server,
	socklen_t server_length,
	const uint8_t *framed,
	size_t framed_length,
	uint8_t *answer,
	size_t capacity,
	int64_t deadline)
{
	uint8_t prefix[2];
	socklen_t error_length;
	size_t length;
	int error;

	/* The connection: at once, or when the socket can be written. */
	if (connect(descriptor, server, server_length) != 0) {
		if (errno != EINPROGRESS && errno != EINTR)
			return -1;
		if (resolver_stream_wait(descriptor, POLLOUT, deadline) != 0)
			return -1;
		error = 0;
		error_length = sizeof(error);
		if (getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &error, &error_length) != 0 || error != 0)
			return -1;
	}

	/* The question, then the answer's length and the answer. */
	if (resolver_stream_send(descriptor, framed, framed_length, deadline) != 0 ||
	    resolver_stream_receive(descriptor, prefix, 2U, deadline) != 0)
		return -1;
	length = (size_t)prefix[0] << 8 | prefix[1];
	if (length > capacity)
		return -2;
	if (resolver_stream_receive(descriptor, answer, length, deadline) != 0)
		return -1;

	/* Returns the computed result. */
	return (ssize_t)length;
}

/* Waits until the socket is ready for events: 0, or -1 when the deadline passes or poll fails. */
static int
resolver_stream_wait(
	int descriptor,
	short events,
	int64_t deadline)
{
	struct pollfd poller;
	int64_t remaining;
	int ready;

	/* Continue until the operation reaches a terminal state. */
	while (1) {
		remaining = deadline - resolver_now_ms();
		if (remaining <= 0)
			return -1;
		if (remaining > INT_MAX)
			remaining = INT_MAX;
		poller.fd = descriptor;
		poller.events = events;
		poller.revents = 0;
		ready = poll(&poller, 1, (int)remaining);

		/* An error or a hang-up is ready too: the next call reports it. */
		if (ready > 0)
			return 0;
		if (ready == 0 || errno != EINTR)
			return -1;
	}
}

/* Sends all of a buffer before the deadline: 0, or -1. */
static int
resolver_stream_send(
	int descriptor,
	const uint8_t *buffer,
	size_t length,
	int64_t deadline)
{
	ssize_t count;

	/* Process each remaining element. */
	while (length != 0U) {
		count = send(descriptor, buffer, length, MSG_NOSIGNAL);
		if (count > 0) {
			buffer += count;
			length -= (size_t)count;
			continue;
		}
		if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
			if (resolver_stream_wait(descriptor, POLLOUT, deadline) != 0)
				return -1;
			continue;
		}
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Reads exactly length bytes before the deadline: 0, or -1 (the peer closed, an error, or the time over). */
static int
resolver_stream_receive(
	int descriptor,
	uint8_t *buffer,
	size_t length,
	int64_t deadline)
{
	ssize_t count;

	/* Process each remaining element. */
	while (length != 0U) {
		count = recv(descriptor, buffer, length, 0);
		if (count > 0) {
			buffer += count;
			length -= (size_t)count;
			continue;
		}
		if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
			if (resolver_stream_wait(descriptor, POLLIN, deadline) != 0)
				return -1;
			continue;
		}
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the parse service operation. */
static int
parse_service(
	const char *service,
	const char *protocol,
	uint16_t *port)
{
	char *end;
	unsigned long value;

	/* Handles the service availability. */
	if (service == NULL) {
		*port = 0;
		/* Reports successful completion. */
		return 0;
	}
	value = strtoul(service, &end, 10);

	/* A name that is not a number is looked up in the service database. */
	if (*service == '\0' || *end != '\0') {
		const struct servent *entry;

		entry = getservbyname(service, protocol);
		if (entry == NULL)
			return EAI_SERVICE;
		*port = ntohs((uint16_t)entry->s_port);

		/* Reports successful completion. */
		return 0;
	}

	/* Handles the service condition. */
	if (value > 65535U)
		return EAI_SERVICE;
	*port = (uint16_t)value;
	/* Reports successful completion. */
	return 0;
}

/* Supports the make ptr name operation. */
static int
make_ptr_name(
	struct in_addr address,
	char *output,
	size_t capacity)
{
	int function_result;
	uint32_t value;

	value = ntohl(address.s_addr);

	/* Computes the function result. */
	function_result = snprintf(output, capacity, "%u.%u.%u.%u.in-addr.arpa",
			value & 255U, value >> 8 & 255U, value >> 16 & 255U,
			value >> 24 & 255U) >= (int)capacity
		   ? EAI_OVERFLOW
		   : 0;

	/* Returns the computed result. */
	return function_result;
}

/* ------------------------------------------------------------------ *
 * The service database
 *
 * /etc/services is read line by line.  A returned entry points into
 * per-thread storage that the next call on the same thread reuses, which is
 * what the historical interface promises.
 * ------------------------------------------------------------------ */

#define SERVICE_ALIAS_MAX 8
#define SERVICE_LINE_MAX 256

struct service_state {
	FILE *file;
	int keep_open;
	struct servent entry;
	char name[64];
	char proto[16];
	char alias_text[SERVICE_ALIAS_MAX][64];
	char *aliases[SERVICE_ALIAS_MAX + 1];
};

static __thread struct service_state service_state;

/*
 * Supports the field splitting operation.
 *
 * Returns the next blank-separated field and advances the cursor past it.
 * This is strtok_r's job, which the C library does not have yet.
 */
static char *
next_field(
	char **cursor)
{
	char *text, *start;

	text = *cursor;

	/* Continue while the operation condition remains true. */
	while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n')
		text++;

	/* Reports that no result is available. */
	if (*text == '\0') {
		*cursor = text;
		return NULL;
	}
	start = text;

	/* Continue while the operation condition remains true. */
	while (*text != '\0' && *text != ' ' && *text != '\t' &&
	       *text != '\r' && *text != '\n')
		text++;

	/* Terminates the field unless the line already ended. */
	if (*text != '\0')
		*text++ = '\0';
	*cursor = text;

	/* Returns the computed result. */
	return start;
}

/* Supports the service state operation. */
static struct service_state *
service_context(void)
{
	/* Returns the computed result. */
	return &service_state;
}

/* Supports the service open operation. */
static int
service_open(
	struct service_state *state)
{
	/* Handles the already open condition. */
	if (state->file != NULL)
		return 0;
	state->file = fopen("/etc/services", "r");

	/* Handles the file availability. */
	if (state->file == NULL)
		return -1;

	/* Reports successful completion. */
	return 0;
}

/*
 * Reads the next entry into the thread's storage.
 *
 * A line is "name port/protocol [alias...]"; anything from a '#' is a
 * comment.  A malformed line is skipped rather than ending the walk.
 */
static struct servent *
service_next(
	struct service_state *state)
{
	char line[SERVICE_LINE_MAX];
	char *text, *field, *slash, *end;
	unsigned long port;
	unsigned count;

	/* Process input until it is exhausted. */
	while (fgets(line, sizeof(line), state->file) != NULL) {
		text = strchr(line, '#');
		if (text != NULL)
			*text = '\0';

		/* Takes the service name. */
		text = line;
		field = next_field(&text);
		if (field == NULL)
			continue;
		if (strlen(field) >= sizeof(state->name))
			continue;
		strcpy(state->name, field);

		/* Takes the port and protocol, which share one field. */
		field = next_field(&text);
		if (field == NULL)
			continue;
		slash = strchr(field, '/');
		if (slash == NULL)
			continue;
		*slash++ = '\0';
		port = strtoul(field, &end, 10);
		if (*field == '\0' || *end != '\0' || port > 65535U)
			continue;
		if (strlen(slash) >= sizeof(state->proto))
			continue;
		strcpy(state->proto, slash);

		/* Takes any further names for the same entry. */
		count = 0;
		while (count < SERVICE_ALIAS_MAX) {
			field = next_field(&text);
			if (field == NULL)
				break;
			if (strlen(field) >= sizeof(state->alias_text[0]))
				continue;
			strcpy(state->alias_text[count], field);
			state->aliases[count] = state->alias_text[count];
			count++;
		}
		state->aliases[count] = NULL;

		state->entry.s_name = state->name;
		state->entry.s_aliases = state->aliases;
		state->entry.s_port = (int)htons((uint16_t)port);
		state->entry.s_proto = state->proto;

		/* Returns the computed result. */
		return &state->entry;
	}

	/* Reports that no result is available. */
	return NULL;
}

/*
 * Implements the setservent operation.
 */
void
setservent(int keep_open)
{
	struct service_state *state;

	state = service_context();
	state->keep_open = keep_open != 0;

	/* Restarts the walk when the database is already open. */
	if (state->file != NULL)
		rewind(state->file);
	else
		(void)service_open(state);
}

/*
 * Implements the endservent operation.
 */
void
endservent(void)
{
	struct service_state *state;

	state = service_context();

	/* Handles the file availability. */
	if (state->file != NULL) {
		(void)fclose(state->file);
		state->file = NULL;
	}
	state->keep_open = 0;
}

/*
 * Implements the getservent operation.
 */
struct servent *
getservent(void)
{
	struct service_state *state;

	state = service_context();

	/* Handles a failed open operation. */
	if (service_open(state) != 0)
		return NULL;

	/* Returns the computed result. */
	return service_next(state);
}

/* Supports the service lookup operation. */
static struct servent *
service_find(
	const char *name,
	int port,
	const char *protocol)
{
	struct service_state *state;
	struct servent *entry;
	unsigned index;
	int matched;

	state = service_context();

	/* Handles a failed open operation. */
	if (service_open(state) != 0)
		return NULL;
	rewind(state->file);

	/* Process each remaining element. */
	while ((entry = service_next(state)) != NULL) {
		/* Skips an entry for a different protocol. */
		if (protocol != NULL && strcmp(entry->s_proto, protocol) != 0)
			continue;

		/* Selects by name, including the further names. */
		if (name != NULL) {
			matched = strcmp(entry->s_name, name) == 0;
			for (index = 0; !matched &&
			     entry->s_aliases[index] != NULL; index++)
				matched = strcmp(entry->s_aliases[index],
						 name) == 0;
			if (!matched)
				continue;
		} else if (entry->s_port != port) {
			continue;
		}

		/* Leaves the database open only when asked to. */
		if (!state->keep_open) {
			(void)fclose(state->file);
			state->file = NULL;
		}

		/* Returns the computed result. */
		return entry;
	}

	/* Leaves the database open only when asked to. */
	if (!state->keep_open) {
		(void)fclose(state->file);
		state->file = NULL;
	}

	/* Reports that no result is available. */
	return NULL;
}

/*
 * Implements the getservbyname operation.
 */
struct servent *
getservbyname(const char *name, const char *protocol)
{
	/* Handles the name availability. */
	if (name == NULL)
		return NULL;

	/* Returns the computed result. */
	return service_find(name, 0, protocol);
}

/*
 * Implements the getservbyport operation.
 */
struct servent *
getservbyport(int port, const char *protocol)
{
	/* Returns the computed result. */
	return service_find(NULL, port, protocol);
}

/* ------------------------------------------------------------------ *
 * The host database
 *
 * These are the interfaces POSIX.1-2008 removed.  They are answered from the
 * same resolver getaddrinfo uses, so there is one name service and not two,
 * and the result lives in per-thread storage the next call reuses.
 * gethostent, sethostent and endhostent walk /etc/hosts (below).
 * ------------------------------------------------------------------ */

#define HOST_ADDRESS_MAX 8

struct host_state {
	int error;
	struct hostent entry;
	char name[256];
	struct in_addr addresses[HOST_ADDRESS_MAX];
	char *address_list[HOST_ADDRESS_MAX + 1];
	char *aliases[1];
};

static __thread struct host_state host_state;

/*
 * Implements the h_errno location operation.
 */
int *
__h_errno_location(void)
{
	/* Returns the computed result. */
	return &host_state.error;
}

/*
 * Implements the hstrerror operation.
 */
const char *
hstrerror(int error)
{
	/* Selects the matching description. */
	switch (error) {
	case 0:
		return "Resolver error 0";
	case HOST_NOT_FOUND:
		return "Unknown host";
	case TRY_AGAIN:
		return "Host name lookup failure";
	case NO_RECOVERY:
		return "Unknown server error";
	case NO_DATA:
		return "No address associated with name";
	default:
		break;
	}

	/* Returns the computed result. */
	return "Unknown resolver error";
}

/* Supports the host error translation operation. */
static int
host_error_of(
	int error)
{
	/* Selects the matching description. */
	switch (error) {
	case EAI_NONAME:
	case EAI_ADDRFAMILY:
		return HOST_NOT_FOUND;
	case EAI_AGAIN:
		return TRY_AGAIN;
	case EAI_MEMORY:
	case EAI_SYSTEM:
	case EAI_FAIL:
		return NO_RECOVERY;
	default:
		break;
	}

	/* Returns the computed result. */
	return NO_RECOVERY;
}

/* Supports the host entry publication operation. */
static struct hostent *
host_publish(
	struct host_state *state,
	const char *name,
	unsigned count)
{
	unsigned index;

	/* Handles the absence of any address. */
	if (count == 0) {
		state->error = HOST_NOT_FOUND;
		return NULL;
	}

	/* Process each remaining element. */
	for (index = 0; index < count; index++)
		state->address_list[index] = (char *)&state->addresses[index];
	state->address_list[count] = NULL;
	state->aliases[0] = NULL;

	/* Keeps the reported name inside the thread's storage. */
	if (name != NULL && name != state->name) {
		if (strlen(name) >= sizeof(state->name)) {
			state->error = NO_RECOVERY;
			return NULL;
		}
		strcpy(state->name, name);
	}

	state->entry.h_name = state->name;
	state->entry.h_aliases = state->aliases;
	state->entry.h_addrtype = AF_INET;
	state->entry.h_length = (int)sizeof(struct in_addr);
	state->entry.h_addr_list = state->address_list;
	state->error = 0;

	/* Returns the computed result. */
	return &state->entry;
}

/*
 * Implements the gethostbyname operation.
 */
struct hostent *
gethostbyname(const char *name)
{
	struct host_state *state;
	struct addrinfo hints;
	struct addrinfo *list;
	struct addrinfo *entry;
	struct in_addr literal;
	unsigned count;
	int error;

	state = &host_state;

	/* Rejects a missing name. */
	if (name == NULL) {
		state->error = HOST_NOT_FOUND;
		return NULL;
	}

	/* An address in text form is its own answer. */
	if (inet_aton(name, &literal) != 0) {
		state->addresses[0] = literal;

		/* Returns the computed result. */
		return host_publish(state, name, 1);
	}

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	list = NULL;
	error = getaddrinfo(name, NULL, &hints, &list);

	/* Handles a failed lookup. */
	if (error != 0) {
		state->error = host_error_of(error);
		return NULL;
	}

	/* Collects the addresses the resolver returned. */
	count = 0;
	for (entry = list; entry != NULL && count < HOST_ADDRESS_MAX;
	     entry = entry->ai_next) {
		if (entry->ai_family != AF_INET || entry->ai_addr == NULL)
			continue;
		state->addresses[count++] =
		    ((const struct sockaddr_in *)(const void *)
			entry->ai_addr)->sin_addr;
	}

	/* Prefers the canonical name the resolver reported. */
	if (list != NULL && list->ai_canonname != NULL &&
	    strlen(list->ai_canonname) < sizeof(state->name))
		strcpy(state->name, list->ai_canonname);
	else if (strlen(name) < sizeof(state->name))
		strcpy(state->name, name);
	else
		count = 0;
	freeaddrinfo(list);

	/* Returns the computed result. */
	return host_publish(state, state->name, count);
}

/*
 * Implements the gethostbyaddr operation.
 */
struct hostent *
gethostbyaddr(const void *address, socklen_t length, int family)
{
	struct host_state *state;
	struct sockaddr_in query;
	char name[256];
	int error;

	state = &host_state;

	/* Only IPv4 addresses can be looked up. */
	if (address == NULL || family != AF_INET ||
	    length != sizeof(struct in_addr)) {
		state->error = HOST_NOT_FOUND;
		return NULL;
	}
	memcpy(&state->addresses[0], address, sizeof(struct in_addr));

	memset(&query, 0, sizeof(query));
	query.sin_family = AF_INET;
	query.sin_addr = state->addresses[0];
	error = getnameinfo((const struct sockaddr *)&query, sizeof(query),
	    name, (socklen_t)sizeof(name), NULL, 0, NI_NAMEREQD);

	/* Handles a failed reverse lookup. */
	if (error != 0) {
		state->error = host_error_of(error);
		return NULL;
	}

	/* Returns the computed result. */
	return host_publish(state, name, 1);
}

/* ------------------------------------------------------------------ *
 * The host file walk
 *
 * gethostent walks /etc/hosts, the file gethostbyname reads before the
 * DNS, one IPv4 line at a time (struct hostent carries the first family's
 * addresses here, as gethostbyname's do).  sethostent and endhostent
 * restart and close the walk.
 * ------------------------------------------------------------------ */

#define HOST_LINE_MAX 512
#define HOST_ALIAS_MAX 8

struct host_walk {
	FILE *file;
	int keep_open;
	char alias_text[HOST_ALIAS_MAX][64];
	char *aliases[HOST_ALIAS_MAX + 1];
};

static __thread struct host_walk host_walk;

/*
 * Implements the sethostent operation.
 *
 * Restarts the walk of /etc/hosts; with keep_open the file also stays open
 * between the lookups gethostbyname makes, which read it themselves.
 */
void
sethostent(int keep_open)
{
	host_walk.keep_open = keep_open != 0;

	/* Restarts the walk when the file is already open. */
	if (host_walk.file != NULL)
		rewind(host_walk.file);
}

/*
 * Implements the endhostent operation.
 */
void
endhostent(void)
{
	/* Handles the file availability. */
	if (host_walk.file != NULL) {
		(void)fclose(host_walk.file);
		host_walk.file = NULL;
	}
	host_walk.keep_open = 0;
}

/*
 * Implements the gethostent operation.
 *
 * Returns the next IPv4 line of /etc/hosts: its address, its canonical
 * name and the further names; an IPv6 line or a malformed one is skipped.
 */
struct hostent *
gethostent(void)
{
	struct host_state *state;
	char line[HOST_LINE_MAX];
	char *text, *field, *comment;
	struct in_addr address;
	unsigned count;

	state = &host_state;

	/* Opens the file at the first call. */
	if (host_walk.file == NULL) {
		host_walk.file = fopen("/etc/hosts", "r");
		if (host_walk.file == NULL) {
			state->error = NO_RECOVERY;
			return NULL;
		}
	}

	/* Process input until it is exhausted. */
	while (fgets(line, sizeof(line), host_walk.file) != NULL) {
		comment = strchr(line, '#');
		if (comment != NULL)
			*comment = '\0';

		/* Takes the address, which has to be of the first family. */
		text = line;
		field = next_field(&text);
		if (field == NULL || inet_pton(AF_INET, field, &address) != 1)
			continue;

		/* Takes the canonical name. */
		field = next_field(&text);
		if (field == NULL || strlen(field) >= sizeof(state->name))
			continue;
		strcpy(state->name, field);
		state->addresses[0] = address;
		if (host_publish(state, state->name, 1) == NULL)
			continue;

		/* Takes any further names for the same address. */
		count = 0;
		while (count < HOST_ALIAS_MAX) {
			field = next_field(&text);
			if (field == NULL)
				break;
			if (strlen(field) >= sizeof(host_walk.alias_text[0]))
				continue;
			strcpy(host_walk.alias_text[count], field);
			host_walk.aliases[count] = host_walk.alias_text[count];
			count++;
		}
		host_walk.aliases[count] = NULL;
		state->entry.h_aliases = host_walk.aliases;

		/* Returns the computed result. */
		return &state->entry;
	}

	/* The end of the file. */
	state->error = HOST_NOT_FOUND;

	/* Reports that no result is available. */
	return NULL;
}

/* ------------------------------------------------------------------ *
 * The protocol and network databases
 *
 * /etc/protocols ("name number [alias...]") and /etc/networks ("name
 * network [alias...]") are read line by line the way /etc/services is, and
 * a returned entry lives in per-thread storage the next call reuses.  A
 * system without /etc/protocols is answered from the table below, the
 * assigned numbers (IANA) of the protocols software asks for by name.
 * ------------------------------------------------------------------ */

#define TABLE_LINE_MAX 256
#define TABLE_ALIAS_MAX 8

struct table_state {
	FILE *file;
	int keep_open;
	unsigned builtin_next;
	char name[64];
	char number[64];
	char alias_text[TABLE_ALIAS_MAX][64];
	char *aliases[TABLE_ALIAS_MAX + 1];
};

struct protocol_record {
	const char *name;
	int number;
	const char *alias;
};

static const struct protocol_record protocol_records[] = {
	{ "ip", 0, "IP" },
	{ "icmp", 1, "ICMP" },
	{ "igmp", 2, "IGMP" },
	{ "ipencap", 4, "IP-ENCAP" },
	{ "tcp", 6, "TCP" },
	{ "egp", 8, "EGP" },
	{ "pup", 12, "PUP" },
	{ "udp", 17, "UDP" },
	{ "rdp", 27, "RDP" },
	{ "dccp", 33, "DCCP" },
	{ "ipv6", 41, "IPv6" },
	{ "ipv6-route", 43, "IPv6-Route" },
	{ "ipv6-frag", 44, "IPv6-Frag" },
	{ "rsvp", 46, "RSVP" },
	{ "gre", 47, "GRE" },
	{ "esp", 50, "ESP" },
	{ "ah", 51, "AH" },
	{ "ipv6-icmp", 58, "IPv6-ICMP" },
	{ "ipv6-nonxt", 59, "IPv6-NoNxt" },
	{ "ipv6-opts", 60, "IPv6-Opts" },
	{ "ospf", 89, "OSPFIGP" },
	{ "ipip", 94, "IPIP" },
	{ "etherip", 97, "ETHERIP" },
	{ "pim", 103, "PIM" },
	{ "ipcomp", 108, "IPCOMP" },
	{ "vrrp", 112, "VRRP" },
	{ "l2tp", 115, "L2TP" },
	{ "sctp", 132, "SCTP" },
	{ "udplite", 136, "UDPLite" },
	{ "raw", 255, "RAW" },
};

#define PROTOCOL_RECORD_COUNT \
	(sizeof(protocol_records) / sizeof(protocol_records[0]))

static __thread struct table_state protocol_table;
static __thread struct protoent protocol_entry;
static __thread struct table_state network_table;
static __thread struct netent network_entry;

/* Supports the table open operation; 0 when the file is open. */
static int
table_open(
	struct table_state *state,
	const char *path)
{
	/* Handles the already open condition. */
	if (state->file != NULL)
		return 0;
	state->file = fopen(path, "r");

	/* Handles the file availability. */
	if (state->file == NULL)
		return -1;

	/* Reports successful completion. */
	return 0;
}

/* Supports the table restart operation (setprotoent, setnetent). */
static void
table_restart(
	struct table_state *state,
	const char *path,
	int keep_open)
{
	state->keep_open = keep_open != 0;
	state->builtin_next = 0;

	/* Restarts the walk when the file is already open. */
	if (state->file != NULL)
		rewind(state->file);
	else
		(void)table_open(state, path);
}

/* Supports the table close operation (endprotoent, endnetent). */
static void
table_close(
	struct table_state *state)
{
	/* Handles the file availability. */
	if (state->file != NULL) {
		(void)fclose(state->file);
		state->file = NULL;
	}
	state->keep_open = 0;
	state->builtin_next = 0;
}

/*
 * Reads the next "name number [alias...]" line into the state; anything
 * from a '#' is a comment and a malformed line is skipped.  Returns 0, or
 * -1 at the end of the file.
 */
static int
table_next_line(
	struct table_state *state)
{
	char line[TABLE_LINE_MAX];
	char *text, *field, *comment;
	unsigned count;

	/* Process input until it is exhausted. */
	while (fgets(line, sizeof(line), state->file) != NULL) {
		comment = strchr(line, '#');
		if (comment != NULL)
			*comment = '\0';

		/* Takes the name and the number. */
		text = line;
		field = next_field(&text);
		if (field == NULL || strlen(field) >= sizeof(state->name))
			continue;
		strcpy(state->name, field);
		field = next_field(&text);
		if (field == NULL || strlen(field) >= sizeof(state->number))
			continue;
		strcpy(state->number, field);

		/* Takes any further names for the same entry. */
		count = 0;
		while (count < TABLE_ALIAS_MAX) {
			field = next_field(&text);
			if (field == NULL)
				break;
			if (strlen(field) >= sizeof(state->alias_text[0]))
				continue;
			strcpy(state->alias_text[count], field);
			state->aliases[count] = state->alias_text[count];
			count++;
		}
		state->aliases[count] = NULL;

		/* Reports successful completion. */
		return 0;
	}

	/* Reports that no line is left. */
	return -1;
}

/* Supports the table name match operation: the name or a further name. */
static int
table_names_match(
	const char *name,
	char **aliases,
	const char *wanted)
{
	unsigned index;

	/* Handles the name condition. */
	if (strcmp(name, wanted) == 0)
		return 1;

	/* Compares each further name. */
	for (index = 0; aliases[index] != NULL; index++) {
		if (strcmp(aliases[index], wanted) == 0)
			return 1;
	}

	/* Reports that no name matched. */
	return 0;
}

/*
 * Supports the protocol next operation: the next entry of /etc/protocols,
 * or of the table when the file is not there.
 */
static struct protoent *
protocol_next(void)
{
	struct table_state *state;
	const struct protocol_record *record;
	unsigned long number;
	char *end;

	state = &protocol_table;

	/* Reads the file when there is one. */
	if (state->file != NULL || table_open(state, "/etc/protocols") == 0) {
		while (table_next_line(state) == 0) {
			number = strtoul(state->number, &end, 10);
			if (*end != '\0' || number > 255U)
				continue;
			protocol_entry.p_name = state->name;
			protocol_entry.p_aliases = state->aliases;
			protocol_entry.p_proto = (int)number;

			/* Returns the computed result. */
			return &protocol_entry;
		}

		/* Reports that no result is available. */
		return NULL;
	}

	/* Otherwise walks the table. */
	if (state->builtin_next >= PROTOCOL_RECORD_COUNT)
		return NULL;
	record = &protocol_records[state->builtin_next++];
	strcpy(state->name, record->name);
	strcpy(state->alias_text[0], record->alias);
	state->aliases[0] = state->alias_text[0];
	state->aliases[1] = NULL;
	protocol_entry.p_name = state->name;
	protocol_entry.p_aliases = state->aliases;
	protocol_entry.p_proto = record->number;

	/* Returns the computed result. */
	return &protocol_entry;
}

/* Supports the protocol lookup operation: by name, or by number. */
static struct protoent *
protocol_find(
	const char *name,
	int number)
{
	struct table_state *state;
	struct protoent *entry;

	/* Starts from the first entry, keeping the keep-open request. */
	state = &protocol_table;
	table_restart(state, "/etc/protocols", state->keep_open);

	/* Process each remaining element. */
	while ((entry = protocol_next()) != NULL) {
		if (name != NULL ?
		    table_names_match(entry->p_name, entry->p_aliases, name) :
		    entry->p_proto == number)
			break;
	}

	/* Leaves the file open only when asked to. */
	if (!state->keep_open && state->file != NULL) {
		(void)fclose(state->file);
		state->file = NULL;
	}

	/* Returns the computed result. */
	return entry;
}

/*
 * Implements the setprotoent operation.
 */
void
setprotoent(int keep_open)
{
	table_restart(&protocol_table, "/etc/protocols", keep_open);
}

/*
 * Implements the endprotoent operation.
 */
void
endprotoent(void)
{
	table_close(&protocol_table);
}

/*
 * Implements the getprotoent operation.
 */
struct protoent *
getprotoent(void)
{
	/* Returns the computed result. */
	return protocol_next();
}

/*
 * Implements the getprotobyname operation.
 */
struct protoent *
getprotobyname(const char *name)
{
	/* Handles the name availability. */
	if (name == NULL)
		return NULL;

	/* Returns the computed result. */
	return protocol_find(name, 0);
}

/*
 * Implements the getprotobynumber operation.
 */
struct protoent *
getprotobynumber(int number)
{
	/* Returns the computed result. */
	return protocol_find(NULL, number);
}

/*
 * Supports the network number parsing operation.
 *
 * A network is written as one to four dotted parts, each a decimal, octal
 * (0) or hexadecimal (0x) number below 256, and the parts make the number
 * from the right ("10" is 10, "10.1" is 0x0a01), as inet_network reads it.
 * Returns 0, or -1 for a malformed one.
 */
static int
parse_network(
	const char *text,
	uint32_t *network)
{
	unsigned long part;
	uint32_t value;
	unsigned parts;
	char *end;

	value = 0;
	parts = 0;

	/* Process each dotted part. */
	for (;;) {
		if (*text < '0' || *text > '9')
			return -1;
		part = strtoul(text, &end, 0);
		if (part > 255U || ++parts > 4U)
			return -1;
		value = (value << 8) | (uint32_t)part;
		if (*end == '\0')
			break;
		if (*end != '.')
			return -1;
		text = end + 1;
	}
	*network = value;

	/* Reports successful completion. */
	return 0;
}

/* Supports the network next operation: the next entry of /etc/networks. */
static struct netent *
network_next(void)
{
	struct table_state *state;
	uint32_t network;

	state = &network_table;

	/* Handles a failed open operation. */
	if (table_open(state, "/etc/networks") != 0)
		return NULL;

	/* Process each remaining line. */
	while (table_next_line(state) == 0) {
		if (parse_network(state->number, &network) != 0)
			continue;
		network_entry.n_name = state->name;
		network_entry.n_aliases = state->aliases;
		network_entry.n_addrtype = AF_INET;
		network_entry.n_net = network;

		/* Returns the computed result. */
		return &network_entry;
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the network lookup operation: by name, or by number and type. */
static struct netent *
network_find(
	const char *name,
	uint32_t network,
	int type)
{
	struct table_state *state;
	struct netent *entry;

	/* Starts from the first entry, keeping the keep-open request. */
	state = &network_table;
	table_restart(state, "/etc/networks", state->keep_open);

	/* Process each remaining element. */
	while ((entry = network_next()) != NULL) {
		if (name != NULL ?
		    table_names_match(entry->n_name, entry->n_aliases, name) :
		    entry->n_addrtype == type && entry->n_net == network)
			break;
	}

	/* Leaves the file open only when asked to. */
	if (!state->keep_open && state->file != NULL) {
		(void)fclose(state->file);
		state->file = NULL;
	}

	/* Returns the computed result. */
	return entry;
}

/*
 * Implements the setnetent operation.
 */
void
setnetent(int keep_open)
{
	table_restart(&network_table, "/etc/networks", keep_open);
}

/*
 * Implements the endnetent operation.
 */
void
endnetent(void)
{
	table_close(&network_table);
}

/*
 * Implements the getnetent operation.
 */
struct netent *
getnetent(void)
{
	/* Returns the computed result. */
	return network_next();
}

/*
 * Implements the getnetbyname operation.
 */
struct netent *
getnetbyname(const char *name)
{
	/* Handles the name availability. */
	if (name == NULL)
		return NULL;

	/* Returns the computed result. */
	return network_find(name, 0, AF_INET);
}

/*
 * Implements the getnetbyaddr operation.
 */
struct netent *
getnetbyaddr(uint32_t network, int type)
{
	/* Returns the computed result. */
	return network_find(NULL, network, type);
}

void __resolver_fork_lock(void);
void __resolver_fork_unlock(void);
void __resolver_fork_child(void);

/*
 * Acquires the resolver counter mutex before fork().
 */
void
__resolver_fork_lock(
	void)
{
	/* Holds resolver_counter_lock across fork(). */
	(void)pthread_mutex_lock(&resolver_counter_lock);
}

/*
 * Releases the resolver counter mutex after fork().
 */
void
__resolver_fork_unlock(
	void)
{
	/* Gives resolver_counter_lock back in both parent and child. */
	(void)pthread_mutex_unlock(&resolver_counter_lock);
}

/*
 * Marks the resolver query-ID counter to mix in the child's PID on next use.
 */
void
__resolver_fork_child(
	void)
{
	/* Avoids touching resolver_counter directly when the lock was not held. */
	__atomic_store_n(&resolver_fork_reseed, 1U, __ATOMIC_RELEASE);
}
