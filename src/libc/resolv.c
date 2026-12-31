/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements queries of the caller's own making.
 *
 * getaddrinfo answers one question; this answers any the protocol can
 * carry, and hands the reply back as it arrived so that a caller may read
 * records this library knows nothing about.  The message format is RFC 1035,
 * including the name compression a reply uses to avoid repeating a domain.
 */

#include "resolver-internal.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct __res_state _res;

/* Supports the ns get16 operation. */
unsigned int
ns_get16(
	const unsigned char *at)
{
	/* Returns the computed result. */
	return (unsigned int)(((unsigned)at[0] << 8) | (unsigned)at[1]);
}

/* Supports the ns get32 operation. */
unsigned long
ns_get32(
	const unsigned char *at)
{
	/* Returns the computed result. */
	return ((unsigned long)at[0] << 24) | ((unsigned long)at[1] << 16) |
	       ((unsigned long)at[2] << 8) | (unsigned long)at[3];
}

/* Supports the ns put16 operation. */
void
ns_put16(
	unsigned int value,
	unsigned char *at)
{
	at[0] = (unsigned char)((value >> 8) & 0xffU);
	at[1] = (unsigned char)(value & 0xffU);
}

/* Supports the ns put32 operation. */
void
ns_put32(
	unsigned long value,
	unsigned char *at)
{
	at[0] = (unsigned char)((value >> 24) & 0xffUL);
	at[1] = (unsigned char)((value >> 16) & 0xffUL);
	at[2] = (unsigned char)((value >> 8) & 0xffUL);
	at[3] = (unsigned char)(value & 0xffUL);
}

/*
 * Implements the res init operation.
 *
 * Reads the servers and the search list once, so that a caller may then
 * change them before asking anything.
 */
int
res_init(
	void)
{
	struct resolver_config config;
	unsigned index;

	memset(&_res, 0, sizeof(_res));
	_res.options = RES_DEFAULT | RES_INIT;
	_res.id = (unsigned short)(getpid() & 0xffff);

	/* Takes the servers the system was configured with. */
	(void)resolver_load_config(&config);
	for (index = 0; index < config.count && index < MAXNS; index++) {
		_res.nsaddr_list[index].sin_family = AF_INET;
		_res.nsaddr_list[index].sin_port = htons(53);
		_res.nsaddr_list[index].sin_addr = config.servers[index];
		_res.nscount++;
	}

	/* Its options and search list; the local domain is the list's first. */
	_res.ndots = (int)config.ndots;
	_res.retrans = (int)(config.timeout_ms / 1000U);
	_res.retry = (int)config.attempts;
	for (index = 0; index < config.search_count && index < MAXDNSRCH; index++) {
		memcpy(_res.dnsrch_storage[index], config.search[index], strlen(config.search[index]) + 1U);
		_res.dnsrch[index] = _res.dnsrch_storage[index];
	}
	_res.dnsrch[index] = NULL;
	if (index != 0U)
		memcpy(_res.defdname, config.search[0], strlen(config.search[0]) + 1U);

	/* Falls back to the local host, which is where a server often is. */
	if (_res.nscount == 0) {
		_res.nsaddr_list[0].sin_family = AF_INET;
		_res.nsaddr_list[0].sin_port = htons(53);
		_res.nsaddr_list[0].sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		_res.nscount = 1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Supports the encode name operation.
 *
 * Writes a name as the protocol carries it: each label preceded by its
 * length, and a zero length to end.  A trailing dot is the root and adds
 * nothing.
 */
static int
encode_name(
	const char *name,
	unsigned char *out,
	size_t size)
{
	size_t used;
	size_t label;
	size_t index;

	used = 0;
	index = 0;

	/* Continue while the operation condition remains true. */
	while (name[index] != '\0') {
		/* Measures the label up to the next dot. */
		label = 0;
		while (name[index + label] != '\0' &&
		       name[index + label] != '.')
			label++;

		/* Rejects a label that is empty in the middle, or too long. */
		if (label == 0U || label > NS_MAXLABEL)
			return -1;
		if (used + label + 2U > size)
			return -1;
		out[used++] = (unsigned char)label;
		memcpy(out + used, name + index, label);
		used += label;
		index += label;

		/* Steps over the dot that ended the label. */
		if (name[index] == '.')
			index++;
	}

	/* Handles a destination with no room for the root. */
	if (used + 1U > size)
		return -1;
	out[used++] = 0;

	/* Returns the computed result. */
	return (int)used;
}

/*
 * Implements the dn comp operation.
 *
 * The name is written out in full.  Compression saves room in a reply of
 * many records; a query carries one name, so there is nothing to point back
 * at and nothing to save.
 */
int
dn_comp(
	const char *name,
	unsigned char *out,
	int size,
	unsigned char **pointers,
	unsigned char **last)
{
	(void)pointers;
	(void)last;

	/* Handles the arguments availability. */
	if (name == NULL || out == NULL || size <= 0)
		return -1;

	/* Returns the computed result. */
	return encode_name(name, out, (size_t)size);
}

/*
 * Implements the dn expand operation.
 *
 * Follows the pointers a reply uses to avoid repeating a domain.  Each
 * pointer must lead strictly backwards, which is what stops a reply from
 * sending the reader round a loop.
 */
int
dn_expand(
	const unsigned char *message,
	const unsigned char *end,
	const unsigned char *at,
	char *out,
	int size)
{
	const unsigned char *cursor;
	size_t produced;
	size_t label;
	unsigned offset;
	int consumed;
	int followed;

	/* Handles the arguments availability. */
	if (message == NULL || end == NULL || at == NULL || out == NULL ||
	    size <= 0)
		return -1;
	cursor = at;
	produced = 0;
	consumed = -1;
	followed = 0;

	/* Continue while the operation condition remains true. */
	for (;;) {
		/* Handles a name that runs past the end of the message. */
		if (cursor >= end)
			return -1;
		label = *cursor;

		/* The root ends the name. */
		if (label == 0U) {
			cursor++;
			if (consumed < 0)
				consumed = (int)(cursor - at);
			break;
		}

		/* A pointer leads to where the rest of the name was written. */
		if ((label & 0xc0U) == 0xc0U) {
			if (cursor + 1 >= end)
				return -1;
			offset = (unsigned)((label & 0x3fU) << 8) |
				 (unsigned)cursor[1];

			/* Records where the name itself ended. */
			if (consumed < 0)
				consumed = (int)(cursor + 2 - at);

			/* Refuses a pointer that does not lead backwards. */
			if (message + offset >= cursor)
				return -1;
			cursor = message + offset;

			/* Refuses a reply that points on without end. */
			if (++followed > NS_MAXCDNAME)
				return -1;
			continue;
		}

		/* Rejects a length that is neither a label nor a pointer. */
		if ((label & 0xc0U) != 0U)
			return -1;
		if (cursor + 1 + label > end)
			return -1;

		/* Writes the label, with the dot that separates it. */
		if (produced + label + 2U > (size_t)size)
			return -1;
		if (produced != 0U)
			out[produced++] = '.';
		memcpy(out + produced, cursor + 1, label);
		produced += label;
		cursor += 1 + label;
	}
	out[produced] = '\0';

	/* Returns the computed result. */
	return consumed;
}

/*
 * Implements the dn skipname operation.
 */
int
dn_skipname(
	const unsigned char *at,
	const unsigned char *end)
{
	const unsigned char *cursor;
	size_t label;

	cursor = at;

	/* Continue while the operation condition remains true. */
	while (cursor < end) {
		label = *cursor;
		if (label == 0U)
			return (int)(cursor + 1 - at);

		/* A pointer is the last thing in a name. */
		if ((label & 0xc0U) == 0xc0U)
			return (int)(cursor + 2 - at);
		if ((label & 0xc0U) != 0U)
			return -1;
		cursor += 1 + label;
	}

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the res mkquery operation.
 */
int
res_mkquery(
	int operation,
	const char *name,
	int class_value,
	int type,
	const unsigned char *data,
	int data_length,
	const unsigned char *existing,
	unsigned char *buffer,
	int size)
{
	int used;

	(void)data;
	(void)data_length;
	(void)existing;

	/* Only a query is ever sent from here. */
	if (operation != QUERY || name == NULL || buffer == NULL ||
	    size < NS_HFIXEDSZ + NS_QFIXEDSZ + 2)
		return -1;
	if ((_res.options & RES_INIT) == 0 && res_init() != 0)
		return -1;

	/* The header: one question, and a request to be answered in full. */
	memset(buffer, 0, NS_HFIXEDSZ);
	_res.id = (unsigned short)(_res.id + 1U);
	ns_put16(_res.id, buffer);
	if ((_res.options & RES_RECURSE) != 0)
		buffer[2] = 0x01U;
	ns_put16(1U, buffer + 4);
	used = encode_name(name, buffer + NS_HFIXEDSZ,
			   (size_t)size - NS_HFIXEDSZ);

	/* Handles a name that could not be written. */
	if (used < 0 || NS_HFIXEDSZ + used + NS_QFIXEDSZ > size)
		return -1;
	ns_put16((unsigned)type, buffer + NS_HFIXEDSZ + used);
	ns_put16((unsigned)class_value, buffer + NS_HFIXEDSZ + used + 2);

	/* Returns the computed result. */
	return NS_HFIXEDSZ + used + NS_QFIXEDSZ;
}

/*
 * Supports the stream exchange operation.
 *
 * Asks one server over a stream, where the question and the reply are each
 * preceded by their length, within wait_ms in all.  Only the reply to the
 * question asked counts.  Returns its length, or -1; answer may then hold
 * part of what came.
 */
static int
stream_exchange(
	const struct sockaddr_in *server,
	const unsigned char *query,
	int query_length,
	unsigned char *answer,
	int size,
	unsigned wait_ms)
{
	unsigned char frame[2 + NS_PACKETSZ];
	unsigned char *framed;
	ssize_t length;

	/* The question after its length: on the stack, or for a long one from the heap. */
	framed = frame;
	if (query_length > NS_PACKETSZ) {
		if (query_length > 65535)
			return -1;
		framed = malloc((size_t)query_length + 2U);
		if (framed == NULL)
			return -1;
	}
	ns_put16((unsigned)query_length, framed);
	memcpy(framed + 2, query, (size_t)query_length);
	length = resolver_stream_exchange((const struct sockaddr *)server, sizeof(*server), framed, (size_t)query_length + 2U, answer, (size_t)size, wait_ms);
	if (framed != frame)
		free(framed);

	/* Handles a reply that did not come or is not to this question. */
	if (length <= 0 || !resolver_dns_answers(query, (size_t)query_length, answer, (size_t)length))
		return -1;

	/* Returns the computed result. */
	return (int)length;
}

/*
 * Supports the datagram exchange operation.
 *
 * Sends the question once on a new socket and waits wait_ms for the reply
 * to it.  A datagram from elsewhere, or one that is not the reply to this
 * question, is dropped and the wait goes on to the same end.  Returns the
 * reply's length; -1 when none came; -2 when there is no socket.  On -1,
 * answer may hold a dropped datagram.
 */
static int
datagram_exchange(
	const struct sockaddr_in *server,
	const unsigned char *query,
	int query_length,
	unsigned char *answer,
	int size,
	unsigned wait_ms)
{
	struct sockaddr_in source;
	struct pollfd poller;
	struct msghdr message;
	struct iovec piece;
	int64_t deadline;
	int64_t remaining;
	ssize_t count;
	int descriptor;
	int ready;
	int result;

	descriptor = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return -2;
	if (sendto(descriptor, query, (size_t)query_length, 0, (const struct sockaddr *)server, sizeof(*server)) < 0) {
		(void)close(descriptor);
		return -1;
	}

	/* The datagrams, until the reply or the end of the wait. */
	result = -1;
	deadline = resolver_now_ms() + (int64_t)wait_ms;
	while (result < 0) {
		remaining = deadline - resolver_now_ms();
		if (remaining <= 0)
			break;
		if (remaining > INT_MAX)
			remaining = INT_MAX;
		poller.fd = descriptor;
		poller.events = POLLIN;
		poller.revents = 0;
		ready = poll(&poller, 1, (int)remaining);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			break;
		memset(&source, 0, sizeof(source));
		memset(&message, 0, sizeof(message));
		piece.iov_base = answer;
		piece.iov_len = (size_t)size;
		message.msg_name = &source;
		message.msg_namelen = sizeof(source);
		message.msg_iov = &piece;
		message.msg_iovlen = 1;
		count = recvmsg(descriptor, &message, MSG_DONTWAIT);
		if (count < 0 && (errno == EAGAIN || errno == EINTR))
			continue;
		if (count < 0)
			break;

		/* Only the server's reply to this question. */
		if (source.sin_family != AF_INET ||
		    source.sin_addr.s_addr != server->sin_addr.s_addr ||
		    source.sin_port != server->sin_port)
			continue;
		if (!resolver_dns_answers(query, (size_t)query_length, answer, (size_t)count))
			continue;

		/* A reply longer than the caller's buffer is a truncated one, whatever the server said. */
		if ((message.msg_flags & MSG_TRUNC) != 0)
			answer[2] |= 0x02U;
		result = (int)count;
	}
	(void)close(descriptor);

	/* Returns the computed result. */
	return result;
}

/*
 * Implements the res send operation.
 *
 * Each server is asked in turn, up to retry times, each time waiting
 * retrans seconds for its reply.  A truncated reply is asked for again
 * over a stream unless the caller said not to bother; when the stream
 * gives no reply, the next server is asked.
 */
int
res_send(
	const unsigned char *query,
	int query_length,
	unsigned char *answer,
	int size)
{
	const struct sockaddr_in *server;
	unsigned wait_ms;
	int attempts;
	int attempt;
	int index;
	int result;

	/* Handles the arguments availability. */
	if (query == NULL || answer == NULL || query_length < NS_HFIXEDSZ || size < NS_HFIXEDSZ)
		return -1;
	if ((_res.options & RES_INIT) == 0 && res_init() != 0)
		return -1;

	/* The tries of each server and the wait of each try. */
	attempts = _res.retry > 0 ? _res.retry : 2;
	wait_ms = _res.retrans <= 0 ? 2000U : _res.retrans > INT_MAX / 1000 ? (unsigned)INT_MAX : (unsigned)_res.retrans * 1000U;

	/* Process each remaining element. */
	for (index = 0; index < _res.nscount && index < MAXNS; index++) {
		server = &_res.nsaddr_list[index];

		/* A caller may insist on a stream from the start. */
		if ((_res.options & RES_USEVC) != 0) {
			result = stream_exchange(server, query, query_length, answer, size, wait_ms);
			if (result > 0)
				return result;
			continue;
		}

		/* Process each remaining element. */
		for (attempt = 0; attempt < attempts; attempt++) {
			result = datagram_exchange(server, query, query_length, answer, size, wait_ms);
			if (result == -2)
				return -1;
			if (result < 0)
				continue;
			if ((answer[2] & 0x02U) == 0 || (_res.options & RES_IGNTC) != 0)
				return result;

			/* A truncated reply that fills the buffer would not fit it over a stream either. */
			if (result >= size)
				return result;

			/* A truncated reply: the whole one over a stream, or on to the next server. */
			result = stream_exchange(server, query, query_length, answer, size, wait_ms);
			if (result > 0)
				return result;
			break;
		}
	}

	/* Reports operation failure. */
	return -1;
}

/*
 * Supports the reply outcome operation.
 *
 * Turns what the server said into the error a caller reads from h_errno.
 */
static int
reply_outcome(
	const unsigned char *answer,
	int length)
{
	unsigned code;

	/* Handles a reply too short to hold a header. */
	if (length < NS_HFIXEDSZ) {
		h_errno = NO_RECOVERY;
		return -1;
	}
	code = (unsigned)(answer[3] & 0x0fU);

	/* Dispatch the selected reply code. */
	if (code == NXDOMAIN) {
		h_errno = HOST_NOT_FOUND;
		return -1;
	}
	if (code == SERVFAIL) {
		h_errno = TRY_AGAIN;
		return -1;
	}
	if (code != NOERROR) {
		h_errno = NO_RECOVERY;
		return -1;
	}

	/* A name that exists but has no such record is not a failure. */
	if (ns_get16(answer + 6) == 0U) {
		h_errno = NO_DATA;
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the res query operation.
 */
int
res_query(
	const char *name,
	int class_value,
	int type,
	unsigned char *answer,
	int size)
{
	unsigned char query[NS_PACKETSZ];
	int query_length;
	int length;

	if ((_res.options & RES_INIT) == 0 && res_init() != 0) {
		h_errno = NO_RECOVERY;
		return -1;
	}
	query_length = res_mkquery(QUERY, name, class_value, type, NULL, 0,
				   NULL, query, (int)sizeof(query));

	/* Handles a question that could not be written. */
	if (query_length < 0) {
		h_errno = NO_RECOVERY;
		return -1;
	}
	length = res_send(query, query_length, answer, size);

	/* Handles a server that did not answer. */
	if (length < 0) {
		h_errno = TRY_AGAIN;
		return -1;
	}

	/* Handles a reply that says no. */
	if (reply_outcome(answer, length) != 0)
		return -1;

	/* Returns the computed result. */
	return length;
}

/*
 * Implements the res querydomain operation.
 */
int
res_querydomain(
	const char *name,
	const char *domain,
	int class_value,
	int type,
	unsigned char *answer,
	int size)
{
	char joined[NS_MAXDNAME];

	/* Handles the name availability. */
	if (name == NULL) {
		h_errno = NO_RECOVERY;
		return -1;
	}

	/* A name with no domain is asked for as it stands. */
	if (domain == NULL)
		return res_query(name, class_value, type, answer, size);
	if (strlen(name) + strlen(domain) + 2U > sizeof(joined)) {
		h_errno = NO_RECOVERY;
		return -1;
	}
	(void)snprintf(joined, sizeof(joined), "%s.%s", name, domain);

	/* Returns the computed result. */
	return res_query(joined, class_value, type, answer, size);
}

/*
 * Implements the res search operation.
 *
 * Asks for each name resolver_search_names makes of the name, in turn: a
 * name with enough dots as it stands first, one with fewer after the
 * domains of the search list, and one that ends in a dot alone.  The search
 * list is used for a name without a dot only with RES_DEFNAMES, and for one
 * with a dot only with RES_DNSRCH.  A name the server says is not there, or
 * has no such record, goes on to the next; any other failure ends it.
 */
int
res_search(
	const char *name,
	int class_value,
	int type,
	unsigned char *answer,
	int size)
{
	char names[MAXDNSRCH + 1][RESOLVER_NAME_LENGTH];
	const char *domains[MAXDNSRCH];
	const char *walk;
	unsigned domain_count;
	unsigned count;
	unsigned index;
	int dotted;
	int nodata;
	int result;

	/* Handles the name availability. */
	if (name == NULL) {
		h_errno = NO_RECOVERY;
		return -1;
	}
	if ((_res.options & RES_INIT) == 0 && res_init() != 0) {
		h_errno = NO_RECOVERY;
		return -1;
	}

	/* The search list, when the options allow it for this name. */
	dotted = 0;
	for (walk = name; *walk != '\0'; walk++)
		if (*walk == '.')
			dotted = 1;
	domain_count = 0;
	if ((!dotted && (_res.options & RES_DEFNAMES) != 0) ||
	    (dotted && (_res.options & RES_DNSRCH) != 0)) {
		while (domain_count < MAXDNSRCH && _res.dnsrch[domain_count] != NULL) {
			domains[domain_count] = _res.dnsrch[domain_count];
			domain_count++;
		}
	}
	if (resolver_search_names(name, _res.ndots > 0 ? (unsigned)_res.ndots : 0U, domains, domain_count, names, MAXDNSRCH + 1U, &count) != 0) {
		h_errno = HOST_NOT_FOUND;
		return -1;
	}

	/* Each name until one is answered. */
	nodata = 0;
	for (index = 0; index < count; index++) {
		result = res_query(names[index], class_value, type, answer, size);
		if (result >= 0)
			return result;
		if (h_errno == NO_DATA)
			nodata = 1;
		else if (h_errno != HOST_NOT_FOUND)
			return -1;
	}
	h_errno = nodata ? NO_DATA : HOST_NOT_FOUND;

	/* Reports operation failure. */
	return -1;
}

/*
 * Supports the collect rdata operation.
 *
 * Copies one record's data into the set being built.
 */
static int
collect_rdata(
	struct rdatainfo *into,
	const unsigned char *data,
	unsigned length)
{
	into->rdi_data = malloc(length != 0U ? length : 1U);

	/* Handles a failed malloc operation. */
	if (into->rdi_data == NULL)
		return -1;
	memcpy(into->rdi_data, data, length);
	into->rdi_length = length;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the getrrsetbyname operation.
 *
 * Reports every record of one type under one name, together with the
 * signatures over them, because a caller checking a signature needs both
 * and needs to know they came from the same reply.  Whether the server
 * says it checked them itself is reported in the flags.
 */
int
getrrsetbyname(
	const char *name,
	unsigned int rdclass,
	unsigned int rdtype,
	unsigned int flags,
	struct rrsetinfo **result)
{
	unsigned char answer[NS_PACKETSZ * 4];
	char owner[NS_MAXDNAME];
	struct rrsetinfo *set;
	const unsigned char *cursor;
	const unsigned char *end;
	unsigned answers;
	unsigned questions;
	unsigned index;
	unsigned type;
	unsigned record_class;
	unsigned rdlength;
	unsigned covered;
	unsigned rdatas;
	unsigned signatures;
	int length;
	int consumed;
	int outcome;

	/* Handles arguments this call cannot act on. */
	if (name == NULL || result == NULL || flags != 0U)
		return ERRSET_INVAL;
	*result = NULL;
	h_errno = 0;
	length = res_query(name, (int)rdclass, (int)rdtype, answer,
			   (int)sizeof(answer));

	/* Reports what the server said, told apart by h_errno. */
	if (length < 0) {
		if (h_errno == HOST_NOT_FOUND)
			return ERRSET_NONAME;
		if (h_errno == NO_DATA)
			return ERRSET_NODATA;
		return ERRSET_FAIL;
	}
	end = answer + length;
	questions = (unsigned)ns_get16(answer + 4);
	answers = (unsigned)ns_get16(answer + 6);
	cursor = answer + NS_HFIXEDSZ;

	/* Steps over the questions, whose answers follow. */
	for (index = 0; index < questions; index++) {
		consumed = dn_skipname(cursor, end);
		if (consumed < 0 || cursor + consumed + NS_QFIXEDSZ > end)
			return ERRSET_FAIL;
		cursor += consumed + NS_QFIXEDSZ;
	}

	/* Counts what is there before anything is allocated. */
	rdatas = 0;
	signatures = 0;
	owner[0] = '\0';
	{
		const unsigned char *walk = cursor;

		for (index = 0; index < answers; index++) {
			consumed = dn_expand(answer, end, walk, owner,
					     (int)sizeof(owner));
			if (consumed < 0 ||
			    walk + consumed + NS_RRFIXEDSZ > end)
				return ERRSET_FAIL;
			walk += consumed;
			type = (unsigned)ns_get16(walk);
			record_class = (unsigned)ns_get16(walk + 2);
			rdlength = (unsigned)ns_get16(walk + 8);
			walk += NS_RRFIXEDSZ;
			if (walk + rdlength > end)
				return ERRSET_FAIL;
			if (record_class == rdclass && type == rdtype) {
				rdatas++;
			} else if (record_class == rdclass &&
				   (type == T_RRSIG || type == T_SIG) &&
				   rdlength >= 2U) {
				/* A signature says which type it covers. */
				covered = (unsigned)ns_get16(walk);
				if (covered == rdtype)
					signatures++;
			}
			walk += rdlength;
		}
	}

	/* Handles a name that exists with no record of this type. */
	if (rdatas == 0U)
		return ERRSET_NODATA;
	set = calloc(1, sizeof(*set));

	/* Handles a failed calloc operation. */
	if (set == NULL)
		return ERRSET_NOMEMORY;
	set->rri_rdclass = rdclass;
	set->rri_rdtype = rdtype;
	set->rri_rdatas = calloc(rdatas, sizeof(*set->rri_rdatas));
	if (signatures != 0U)
		set->rri_sigs = calloc(signatures, sizeof(*set->rri_sigs));

	/* The server's own word on whether it checked the signatures. */
	if ((answer[3] & 0x20U) != 0U)
		set->rri_flags |= RRSET_VALIDATED;
	if (set->rri_rdatas == NULL ||
	    (signatures != 0U && set->rri_sigs == NULL)) {
		freerrset(set);
		return ERRSET_NOMEMORY;
	}

	/* Process each remaining element. */
	outcome = ERRSET_SUCCESS;
	for (index = 0; index < answers && outcome == ERRSET_SUCCESS;
	     index++) {
		consumed = dn_expand(answer, end, cursor, owner,
				     (int)sizeof(owner));
		if (consumed < 0) {
			outcome = ERRSET_FAIL;
			break;
		}
		cursor += consumed;
		type = (unsigned)ns_get16(cursor);
		record_class = (unsigned)ns_get16(cursor + 2);
		rdlength = (unsigned)ns_get16(cursor + 8);

		/* The set takes its name and time to live from its records. */
		if (record_class == rdclass && type == rdtype &&
		    set->rri_name == NULL) {
			set->rri_ttl = (unsigned)ns_get32(cursor + 4);
			set->rri_name = strdup(owner);
			if (set->rri_name == NULL)
				outcome = ERRSET_NOMEMORY;
		}
		cursor += NS_RRFIXEDSZ;
		if (outcome != ERRSET_SUCCESS)
			break;
		if (record_class == rdclass && type == rdtype) {
			if (collect_rdata(&set->rri_rdatas[set->rri_nrdatas],
					  cursor, rdlength) != 0)
				outcome = ERRSET_NOMEMORY;
			else
				set->rri_nrdatas++;
		} else if (record_class == rdclass &&
			   (type == T_RRSIG || type == T_SIG) &&
			   rdlength >= 2U &&
			   (unsigned)ns_get16(cursor) == rdtype) {
			if (collect_rdata(&set->rri_sigs[set->rri_nsigs],
					  cursor, rdlength) != 0)
				outcome = ERRSET_NOMEMORY;
			else
				set->rri_nsigs++;
		}
		cursor += rdlength;
	}

	/* Handles a set that could not be completed. */
	if (outcome != ERRSET_SUCCESS) {
		freerrset(set);
		return outcome;
	}
	*result = set;

	/* Reports successful completion. */
	return ERRSET_SUCCESS;
}

/*
 * Implements the freerrset operation.
 */
void
freerrset(
	struct rrsetinfo *set)
{
	unsigned index;

	/* Handles the set availability. */
	if (set == NULL)
		return;

	/* Process each remaining element. */
	if (set->rri_rdatas != NULL) {
		for (index = 0; index < set->rri_nrdatas; index++)
			free(set->rri_rdatas[index].rdi_data);
		free(set->rri_rdatas);
	}

	/* Process each remaining element. */
	if (set->rri_sigs != NULL) {
		for (index = 0; index < set->rri_nsigs; index++)
			free(set->rri_sigs[index].rdi_data);
		free(set->rri_sigs);
	}
	free(set->rri_name);
	free(set);
}
