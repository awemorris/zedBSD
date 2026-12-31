/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD userland dhcp component.
 */

#include "userland/base/net/dhcp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The longest record dhcp_record_format writes, and the most one read may hold. */
#define DHCP_RECORD_TEXT_MAX 1024U

/* The longest line of a record, with its name, its value and its newline (the search list's). */
#define DHCP_RECORD_LINE_MAX 264U

/*
 * The most option 119 data a message carries once its parts are joined
 * (RFC 3396), the longest domain name as text, the longest label, and
 * the most compression pointers followed for one name.
 */
#define DHCP_SEARCH_DATA_MAX 1024U
#define DHCP_NAME_MAX 253U
#define DHCP_LABEL_MAX 63U
#define DHCP_SEARCH_JUMPS_MAX 128U

/*
 * The areas of a message that carry options (RFC 2131 figure 1): the options
 * behind the magic number, and, when option 52 lends them (RFC 2132 section
 * 9.3), the boot file's name (bit 0) and the server's name (bit 1).
 */
#define DHCP_OPTIONS_AT 240U
#define DHCP_FILE_AT 108U
#define DHCP_FILE_SIZE 128U
#define DHCP_SNAME_AT 44U
#define DHCP_SNAME_SIZE 64U
#define DHCP_OVERLOAD_FILE 1U
#define DHCP_OVERLOAD_SNAME 2U

/* The lines of a lease record: its numbers first, then its addresses. */
enum record_field {
	RECORD_LEASE,
	RECORD_RENEW,
	RECORD_REBIND,
	RECORD_OBTAINED,
	RECORD_ADDRESS,
	RECORD_NETMASK,
	RECORD_BROADCAST,
	RECORD_SERVER,
	RECORD_ROUTER,
	RECORD_DNS,
	RECORD_SEARCH,
	RECORD_UNKNOWN
};

/* What the options of a message say that is read only once all of them are in. */
struct option_texts {
	uint8_t search_data[DHCP_SEARCH_DATA_MAX];	/* The joined parts of option 119. */
	size_t search_length;				/* The bytes of SEARCH_DATA in use. */
	int search_lost;				/* Nonzero when the parts did not fit. */
	const uint8_t *domain_name;			/* Option 15, the last one given, or NULL. */
	size_t domain_length;				/* The length of DOMAIN_NAME. */
	unsigned overload;				/* The areas option 52 lends to options. */
};

/* The name each line of a lease record starts with, in record_field's order. */
static const char *const record_names[RECORD_UNKNOWN] = {
	"lease",
	"renew",
	"rebind",
	"obtained",
	"address",
	"netmask",
	"broadcast",
	"server",
	"router",
	"dns",
	"search"
};

static int build_message(uint8_t *packet, size_t capacity, size_t *length, uint8_t type, uint32_t xid, const uint8_t mac[6], uint32_t client_address, int broadcast, uint32_t requested, uint32_t server_identifier);
static void write32(uint8_t *p, uint32_t v);
static void write16(uint8_t *p, uint16_t v);
static int option(uint8_t *packet, size_t capacity, size_t *offset, uint8_t code, const void *value, uint8_t length);
static int read_options(const uint8_t *area, size_t length, struct dhcp_lease *lease, struct option_texts *texts);
static uint32_t read32(const uint8_t *p);
static int record_address(char *text, size_t capacity, size_t *used, const char *name, uint32_t address);
static int record_number(char *text, size_t capacity, size_t *used, const char *name, unsigned long long value);
static int record_line(const char *line, struct dhcp_lease *lease, uint64_t *obtained, unsigned *seen);
static void search_from_list(const uint8_t *data, size_t length, char *search);
static void search_from_name(const uint8_t *value, size_t length, char *search);
static void search_add(char *search, const char *name);
static int search_name_valid(const char *name, size_t length);

/*
 * Builds a DHCPDISCOVER, or a DHCPREQUEST answering an offer.
 *
 * Both ask the server to broadcast its answer, as a client without an
 * address cannot receive one sent to the address it is being offered.
 */
int
dhcp_build(
	uint8_t *packet,
	size_t capacity,
	size_t *length,
	uint8_t type,
	uint32_t xid,
	const uint8_t mac[6],
	uint32_t requested,
	uint32_t server_identifier)
{
	int built;

	/* A DISCOVER names neither an address nor a server. */
	if (type != DHCP_REQUEST) {
		requested = 0;
		server_identifier = 0;
	}

	/* Builds the message with the broadcast flag and no client address. */
	built = build_message(packet, capacity, length, type, xid, mac, 0, 1,
			      requested, server_identifier);
	if (built != 0)
		return -1;

	/* Succeeded: the message is in PACKET. */
	return 0;
}

/*
 * Builds a DHCPREQUEST as RFC 2131 section 4.3.2 asks of each state.
 *
 * ADDRESS is the offered address while selecting, the remembered one in
 * INIT-REBOOT, and the leased one (ciaddr) while renewing or rebinding;
 * SERVER is the offering server's identifier, used only while selecting.
 */
int
dhcp_build_request(
	uint8_t *packet,
	size_t capacity,
	size_t *length,
	enum dhcp_request_state state,
	uint32_t xid,
	const uint8_t mac[6],
	uint32_t address,
	uint32_t server_identifier)
{
	int built;

	/* Chooses what the request carries in its state. */
	switch (state) {
	case DHCP_REQUEST_SELECTING:
		/* The offer is taken from the server that made it. */
		built = build_message(packet, capacity, length, DHCP_REQUEST,
				      xid, mac, 0, 1, address,
				      server_identifier);
		break;
	case DHCP_REQUEST_INIT_REBOOT:
		/* Any server on the link may confirm the address, or refuse it. */
		built = build_message(packet, capacity, length, DHCP_REQUEST,
				      xid, mac, 0, 1, address, 0);
		break;
	case DHCP_REQUEST_RENEWING:
	case DHCP_REQUEST_REBINDING:
		/* The client holds its address, so the answer comes to it directly. */
		built = build_message(packet, capacity, length, DHCP_REQUEST,
				      xid, mac, address, 0, 0, 0);
		break;
	default:
		built = -1;
		break;
	}

	/* Refuses an unknown state, or a packet too small for the message. */
	if (built != 0)
		return -1;

	/* Succeeded: the request is in PACKET. */
	return 0;
}

/*
 * Reads a server's answer to the client of XID and MAC into LEASE.  Returns 0,
 * or -1 when it is not such an answer.
 */
int
dhcp_parse(
	const uint8_t *packet,
	size_t length,
	uint32_t xid,
	const uint8_t mac[6],
	struct dhcp_lease *lease)
{
	struct option_texts texts;
	int status;

	/* Handles a failed read32 operation. */
	if (length < 241U || packet[0] != 2 || packet[1] != 1 ||
	    packet[2] != 6 || read32(packet + 4) != xid ||
	    memcmp(packet + 28, mac, 6) != 0 ||
	    read32(packet + 236) != 0x63825363U)

		/* Reports operation failure. */
		return -1;
	memset(lease, 0, sizeof(*lease));
	memset(&texts, 0, sizeof(texts));
	memcpy(&lease->address, packet + 16, 4U);

	/* The options, and then the areas they say hold more of them (RFC 3396 section 5 gives the order). */
	status = read_options(packet + DHCP_OPTIONS_AT, length - DHCP_OPTIONS_AT, lease, &texts);
	if (status == 0 && (texts.overload & DHCP_OVERLOAD_FILE) != 0U)
		status = read_options(packet + DHCP_FILE_AT, DHCP_FILE_SIZE, lease, &texts);
	if (status == 0 && (texts.overload & DHCP_OVERLOAD_SNAME) != 0U)
		status = read_options(packet + DHCP_SNAME_AT, DHCP_SNAME_SIZE, lease, &texts);
	if (status != 0)
		return -1;

	/* A message without a type is not DHCP. */
	if (lease->message_type == 0)
		return -1;

	/* The search list, or the domain name when the list gives none. */
	if (!texts.search_lost && texts.search_length != 0U)
		search_from_list(texts.search_data, texts.search_length, lease->search);
	if (lease->search[0] == '\0' && texts.domain_name != NULL)
		search_from_name(texts.domain_name, texts.domain_length, lease->search);

	/* A NAK offers no address (RFC 2131 table 3: yiaddr 0); every other answer names one. */
	if (lease->address == 0 && lease->message_type != DHCP_NAK)
		return -1;

	/* Handles the lease condition. */
	if (lease->broadcast == 0 && lease->netmask != 0)
		lease->broadcast = lease->address | ~lease->netmask;

	/* Reports successful completion. */
	return 0;
}

/*
 * Gives a lease's renewal (T1) and rebinding (T2) times in seconds.
 *
 * RFC 2131 section 4.4.5 makes them 0.5 and 0.875 of the lease when the
 * server does not say.  A server's value is taken only when it keeps the
 * order T1 < T2 < lease; otherwise the default stands, so that a lease is
 * always renewed before it is rebound and rebound before it runs out.  An
 * infinite lease is never renewed, and a lease of no length (the server did
 * not say) has no times at all.
 */
void
dhcp_lease_times(
	const struct dhcp_lease *lease,
	uint32_t *renew,
	uint32_t *rebind)
{
	uint64_t length;
	uint64_t t1;
	uint64_t t2;

	/* A lease that never runs out, or of no known length, is not renewed. */
	length = lease->lease_time;
	if (length == DHCP_INFINITE || length == 0U) {
		*renew = (uint32_t)length;
		*rebind = (uint32_t)length;
		return;
	}

	/* T2: the server's when it is within the lease, else seven eighths. */
	t2 = lease->rebinding_time;
	if (t2 == 0U || t2 >= length)
		t2 = length * 7U / 8U;

	/* T1: the server's when it comes before T2, else half the lease. */
	t1 = lease->renewal_time;
	if (t1 == 0U || t1 >= t2)
		t1 = length / 2U;

	/* A T2 so early that half the lease is past it: T1 halfway to it. */
	if (t1 >= t2)
		t1 = t2 / 2U;
	*renew = (uint32_t)t1;
	*rebind = (uint32_t)t2;
}

/*
 * Tells whether two leases configure an interface the same way.
 *
 * The address, its netmask and broadcast address, the router dhcpc
 * installs (the first) and the name servers count; the lease's times and
 * its server's identifier do not, as they change nothing on the interface.
 * Returns 1 when they are the same and 0 when not.
 */
int
dhcp_lease_same(
	const struct dhcp_lease *before,
	const struct dhcp_lease *after)
{
	unsigned index;

	/* The address and its subnet. */
	if (before->address != after->address)
		return 0;
	if (before->netmask != after->netmask)
		return 0;
	if (before->broadcast != after->broadcast)
		return 0;

	/* Whether there is a default route, and through which router. */
	if ((before->router_count == 0U) != (after->router_count == 0U))
		return 0;
	if (before->router_count != 0U &&
	    before->routers[0] != after->routers[0])
		return 0;

	/* The name servers, in their order. */
	if (before->dns_count != after->dns_count)
		return 0;
	for (index = 0; index < before->dns_count; index++) {
		if (before->dns_servers[index] != after->dns_servers[index])
			return 0;
	}

	/* The search list. */
	if (strcmp(before->search, after->search) != 0)
		return 0;

	/* Succeeded: the interface would be configured the same way. */
	return 1;
}

/*
 * Gives the path of an interface's lease record under FORMAT.  Returns 0,
 * or -1 with errno set for a name that does not fit.
 */
static int
record_path_in(
	char *path,
	size_t capacity,
	const char *format,
	const char *interface)
{
	const char *slash;
	int length;

	/* Refuses a name that would leave the record directory. */
	slash = strchr(interface, '/');
	if (interface[0] == '\0' || interface[0] == '.' || slash != NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Names the file in the record directory. */
	length = snprintf(path, capacity, format, interface);
	if (length < 0 || (size_t)length >= capacity) {
		errno = ENAMETOOLONG;
		return -1;
	}

	/* Succeeded: the path is in PATH. */
	return 0;
}

/*
 * Gives the path of an interface's lease record that outlives a restart.
 * Returns 0, or -1 with errno set for a name that does not fit.
 */
int
dhcp_record_path(
	char *path,
	size_t capacity,
	const char *interface)
{
	/* The copy under the persistent directory. */
	return record_path_in(path, capacity, DHCP_RECORD_FORMAT, interface);
}

/*
 * Gives the path of an interface's runtime lease record, the one that is
 * written even when the persistent file system is not.  Returns 0, or -1
 * with errno set for a name that does not fit.
 */
int
dhcp_record_runtime_path(
	char *path,
	size_t capacity,
	const char *interface)
{
	/* The copy under the runtime directory. */
	return record_path_in(path, capacity, DHCP_RUNTIME_FORMAT, interface);
}

/*
 * Tells whether an interface has a lease record, in either place.  Returns
 * 1 when it has one, 0 when it has none.
 */
int
dhcp_record_exists(
	const char *interface)
{
	char path[DHCP_RECORD_PATH_MAX];
	int failed;

	/* The runtime copy, which is the one written first. */
	failed = dhcp_record_runtime_path(path, sizeof(path), interface);
	if (failed == 0)
		failed = access(path, F_OK);
	if (failed == 0)
		return 1;

	/* The copy that outlives a restart. */
	failed = dhcp_record_path(path, sizeof(path), interface);
	if (failed == 0)
		failed = access(path, F_OK);
	if (failed == 0)
		return 1;

	/* Neither place holds one. */
	return 0;
}

/*
 * Writes a lease as the text of its record: one "name value" line for each
 * of the address, netmask, broadcast address, server, routers, name
 * servers, the lease's length, its T1 and T2 as dhcp_lease_times gives
 * them, and OBTAINED, the wall-clock second it was obtained at.  Returns
 * the length of the text, or -1 when it does not fit.
 */
int
dhcp_record_format(
	char *text,
	size_t capacity,
	const struct dhcp_lease *lease,
	uint64_t obtained)
{
	uint32_t renew;
	uint32_t rebind;
	unsigned index;
	size_t used;
	int failed;
	int length;

	/* The configuration the lease gives the interface. */
	used = 0;
	failed = record_address(text, capacity, &used, "address", lease->address);
	if (failed == 0)
		failed = record_address(text, capacity, &used, "netmask", lease->netmask);
	if (failed == 0)
		failed = record_address(text, capacity, &used, "broadcast", lease->broadcast);
	if (failed == 0)
		failed = record_address(text, capacity, &used, "server", lease->server_identifier);

	/* The routers and the name servers, in the order the server gave them. */
	for (index = 0; failed == 0 && index < lease->router_count; index++)
		failed = record_address(text, capacity, &used, "router", lease->routers[index]);
	for (index = 0; failed == 0 && index < lease->dns_count; index++)
		failed = record_address(text, capacity, &used, "dns", lease->dns_servers[index]);

	/* The search list, when the lease has one. */
	if (failed == 0 && lease->search[0] != '\0') {
		length = snprintf(text + used, capacity - used, "search %s\n", lease->search);
		if (length < 0 || (size_t)length >= capacity - used)
			failed = -1;
		else
			used += (size_t)length;
	}

	/* The lease's times, T1 and T2 as they are to be kept. */
	dhcp_lease_times(lease, &renew, &rebind);
	if (failed == 0)
		failed = record_number(text, capacity, &used, "lease", lease->lease_time);
	if (failed == 0)
		failed = record_number(text, capacity, &used, "renew", renew);
	if (failed == 0)
		failed = record_number(text, capacity, &used, "rebind", rebind);
	if (failed == 0)
		failed = record_number(text, capacity, &used, "obtained", obtained);

	/* Refuses a record that did not fit. */
	if (failed != 0)
		return -1;

	/* Succeeded: the length of the text. */
	return (int)used;
}

/*
 * Reads a lease record's text back into a lease (its message type DHCPACK,
 * its T1 and T2 those the record kept) and the second it was obtained at.
 * Returns 0, or -1 when the text is not a whole record: the address, the
 * netmask, the server and the lease's length are required.
 */
int
dhcp_record_parse(
	const char *text,
	struct dhcp_lease *lease,
	uint64_t *obtained)
{
	char line[DHCP_RECORD_LINE_MAX];
	const char *end;
	size_t length;
	unsigned seen;
	int failed;

	/* Starts from nothing known. */
	memset(lease, 0, sizeof(*lease));
	*obtained = 0;
	seen = 0;

	/* Reads the record a line at a time. */
	while (*text != '\0') {
		end = strchr(text, '\n');
		if (end == NULL)
			end = text + strlen(text);
		length = (size_t)(end - text);

		/* Refuses a line longer than any the record writes. */
		if (length >= sizeof(line))
			return -1;
		memcpy(line, text, length);
		line[length] = '\0';

		/* Takes the line's value into the lease. */
		failed = record_line(line, lease, obtained, &seen);
		if (failed != 0)
			return -1;
		text = *end == '\n' ? end + 1 : end;
	}

	/* Refuses a record without the address, netmask, server and length. */
	if ((seen & 0x0fU) != 0x0fU || lease->address == 0U)
		return -1;
	lease->message_type = DHCP_ACK;

	/* Succeeded: the lease is in LEASE. */
	return 0;
}

/*
 * Puts TEXT in PATH whole (a new file renamed over the old one), after
 * making PARENT and DIRECTORY when they are missing.  Returns 0, or -1 with
 * errno set: EPERM when DIRECTORY is not this user's alone to write.
 */
static int
record_store(
	const char *parent,
	const char *directory,
	const char *path,
	const char *text)
{
	char temporary[DHCP_RECORD_PATH_MAX + 24U];
	struct stat attributes;
	uid_t self;
	ssize_t written;
	size_t offset;
	int descriptor;
	int length;
	int failed;
	int status;
	int saved;

	/* The directory, which a fresh image does not have. */
	(void)mkdir(parent, 0755);
	(void)mkdir(directory, 0755);

	/* One that was there may be a link, or a place where someone else can leave one. */
	status = lstat(directory, &attributes);
	if (status != 0)
		return -1;
	self = geteuid();
	if (!S_ISDIR(attributes.st_mode) ||
	    attributes.st_uid != self ||
	    (attributes.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		errno = EPERM;
		return -1;
	}

	/* A new file beside the record, named for this process. */
	length = snprintf(temporary, sizeof(temporary), "%s.%ld", path,
			  (long)getpid());
	if (length < 0 || (size_t)length >= sizeof(temporary)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (descriptor < 0)
		return -1;

	/* Writes the whole text and makes it durable. */
	offset = 0;
	failed = 0;
	length = (int)strlen(text);
	while (failed == 0 && offset < (size_t)length) {
		written = write(descriptor, text + offset, (size_t)length - offset);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0) {
			failed = written < 0 ? errno : EIO;
			break;
		}
		offset += (size_t)written;
	}
	if (failed == 0) {
		status = fsync(descriptor);
		if (status != 0)
			failed = errno;
	}
	status = close(descriptor);
	if (status != 0 && failed == 0)
		failed = errno;

	/* Puts the new record in place of the old one. */
	if (failed == 0) {
		status = rename(temporary, path);
		if (status != 0)
			failed = errno;
	}

	/* Leaves no half-written file behind on failure. */
	if (failed != 0) {
		saved = failed;
		(void)unlink(temporary);
		errno = saved;
		return -1;
	}

	/* Succeeded: the text is in PATH. */
	return 0;
}

/*
 * Records an interface's lease, replacing the record before it whole, and
 * makes the record directories when they are missing.  The runtime copy is
 * always written and its outcome is the one returned: a root file system
 * that refuses writes must not make a lease unrecorded.  The copy that
 * outlives a restart is written as well, and is left when it cannot be.
 * Returns 0, or -1 with errno set.
 */
int
dhcp_record_write(
	const char *interface,
	const struct dhcp_lease *lease,
	uint64_t obtained)
{
	char runtime_path[DHCP_RECORD_PATH_MAX];
	char path[DHCP_RECORD_PATH_MAX];
	char text[DHCP_RECORD_TEXT_MAX];
	int length;
	int failed;
	int saved;

	/* The record's paths, and the text that goes in them. */
	failed = dhcp_record_runtime_path(runtime_path, sizeof(runtime_path), interface);
	if (failed != 0)
		return -1;
	failed = dhcp_record_path(path, sizeof(path), interface);
	if (failed != 0)
		return -1;
	length = dhcp_record_format(text, sizeof(text), lease, obtained);
	if (length < 0) {
		errno = EOVERFLOW;
		return -1;
	}

	/* The runtime copy, whose outcome is the record's. */
	failed = record_store(DHCP_RUNTIME_PARENT, DHCP_RUNTIME_DIRECTORY,
			      runtime_path, text);
	saved = errno;

	/* The copy that outlives a restart, as far as its file system lets. */
	(void)record_store(DHCP_RECORD_PARENT, DHCP_RECORD_DIRECTORY, path, text);

	/* Reports the runtime copy's outcome. */
	if (failed != 0) {
		errno = saved;
		return -1;
	}

	/* Succeeded: the lease is recorded. */
	return 0;
}

/*
 * Reads the lease record in PATH.  Returns 0, or -1 with errno set: ENOENT
 * when there is none, EINVAL when it is not a whole record.
 */
static int
record_read_file(
	const char *path,
	struct dhcp_lease *lease,
	uint64_t *obtained)
{
	char text[DHCP_RECORD_TEXT_MAX];
	ssize_t count;
	size_t used;
	int descriptor;
	int failed;

	/* Opens the record. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return -1;

	/* Reads all of it, which is never more than a record can be. */
	used = 0;
	failed = 0;
	while (used < sizeof(text) - 1U) {
		count = read(descriptor, text + used, sizeof(text) - 1U - used);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0) {
			failed = errno;
			break;
		}
		if (count == 0)
			break;
		used += (size_t)count;
	}
	(void)close(descriptor);
	text[used] = '\0';

	/* Refuses a record that could not be read. */
	if (failed != 0) {
		errno = failed;
		return -1;
	}

	/* Takes the lease from the text. */
	failed = dhcp_record_parse(text, lease, obtained);
	if (failed != 0) {
		errno = EINVAL;
		return -1;
	}

	/* Succeeded: the recorded lease is in LEASE. */
	return 0;
}

/*
 * Reads an interface's lease record: the runtime copy, and the copy that
 * outlives a restart when there is no runtime one.  Returns 0, or -1 with
 * errno set: ENOENT when there is none, EINVAL when it is not a whole
 * record.
 */
int
dhcp_record_read(
	const char *interface,
	struct dhcp_lease *lease,
	uint64_t *obtained)
{
	char path[DHCP_RECORD_PATH_MAX];
	int failed;

	/* The runtime copy, which is the newest. */
	failed = dhcp_record_runtime_path(path, sizeof(path), interface);
	if (failed != 0)
		return -1;
	failed = record_read_file(path, lease, obtained);
	if (failed == 0)
		return 0;

	/* A copy that is damaged or unreadable is the answer; one that is not there is not. */
	if (errno != ENOENT && errno != ENOTDIR)
		return -1;

	/* None there: the copy kept across a restart. */
	failed = dhcp_record_path(path, sizeof(path), interface);
	if (failed != 0)
		return -1;
	return record_read_file(path, lease, obtained);
}

/*
 * Forgets an interface's lease record, in both places.  Returns 0 when
 * there is none now, or -1 with errno set.
 */
int
dhcp_record_forget(
	const char *interface)
{
	char path[DHCP_RECORD_PATH_MAX];
	int failed;
	int saved;

	/* The runtime copy; one that is not there is forgotten already. */
	saved = 0;
	failed = dhcp_record_runtime_path(path, sizeof(path), interface);
	if (failed != 0)
		return -1;
	failed = unlink(path);
	if (failed != 0 && errno != ENOENT)
		saved = errno;

	/* The copy kept across a restart, whatever became of the first. */
	failed = dhcp_record_path(path, sizeof(path), interface);
	if (failed != 0)
		return -1;
	failed = unlink(path);
	if (failed != 0 && errno != ENOENT && saved == 0)
		saved = errno;

	/* Reports the first removal that failed. */
	if (saved != 0) {
		errno = saved;
		return -1;
	}

	/* Succeeded: no record is left. */
	return 0;
}

/*
 * Starts a held lease's schedule from STARTED, when the transaction that
 * had it began (RFC 2131 section 4.4.5 counts T1 and T2 from the request),
 * with the lease's length and its T1 and T2 in seconds.  A lease that
 * never runs out, or of no known length, has no step at all.
 */
void
dhcp_schedule_start(
	struct dhcp_schedule *schedule,
	uint64_t started,
	uint32_t lease,
	uint32_t renew,
	uint32_t rebind)
{
	/* Nothing is to be done for a lease that is not timed. */
	memset(schedule, 0, sizeof(*schedule));
	if (lease == DHCP_INFINITE || lease == 0U)
		return;

	/* T1, T2 and the end, and T1 the first step. */
	schedule->renew_at = started + (uint64_t)renew * 1000000ULL;
	schedule->rebind_at = started + (uint64_t)rebind * 1000000ULL;
	schedule->expire_at = started + (uint64_t)lease * 1000000ULL;
	schedule->due = schedule->renew_at;
}

/*
 * Gives the step a held lease is to take at NOW.  An end that has passed
 * comes first, whatever else is due: a clock that jumped past T1, T2 and
 * the end together gives the lease up rather than asking to keep it.
 */
enum dhcp_step
dhcp_schedule_step(
	const struct dhcp_schedule *schedule,
	uint64_t now)
{
	/* A lease past its end is given up. */
	if (schedule->expire_at != 0U && now >= schedule->expire_at)
		return DHCP_STEP_EXPIRE;

	/* Nothing is due yet, or ever. */
	if (schedule->due == 0U || now < schedule->due)
		return DHCP_STEP_NONE;

	/* A lease to be confirmed is confirmed before anything else. */
	if (schedule->verify)
		return DHCP_STEP_VERIFY;

	/* Past T2 any server is asked; before it, the lease's own. */
	if (now >= schedule->rebind_at)
		return DHCP_STEP_REBIND;

	/* Reports that the lease is to be renewed. */
	return DHCP_STEP_RENEW;
}

/*
 * Plans the next try of a refresh no server answered at NOW: half the time
 * left to T2 while renewing, half the time left to the end while rebinding,
 * but not sooner than a minute, and never later than that boundary (RFC
 * 2131 section 4.4.5).  A confirmation not answered is not tried again: the
 * lease goes on to its renewal, or its rebinding when T1 has passed.
 */
void
dhcp_schedule_unanswered(
	struct dhcp_schedule *schedule,
	uint64_t now)
{
	uint64_t boundary;
	uint64_t wait;

	/* A lease that is not timed has nothing to try again. */
	if (schedule->expire_at == 0U)
		return;

	/* An unanswered confirmation leaves the lease to its own times. */
	if (schedule->verify) {
		schedule->verify = 0;
		schedule->due = schedule->renew_at;
		if (schedule->due < now)
			schedule->due = now;
		return;
	}

	/* The boundary the wait runs to: T2 while renewing, the end after it. */
	boundary = schedule->expire_at;
	if (now < schedule->rebind_at)
		boundary = schedule->rebind_at;

	/* Half the time left, a minute at least, and no later than the boundary. */
	wait = 0;
	if (boundary > now)
		wait = (boundary - now) / 2U;
	if (wait < DHCP_RETRANSMIT_MINIMUM_US)
		wait = DHCP_RETRANSMIT_MINIMUM_US;
	schedule->due = now + wait;
	if (schedule->due > boundary)
		schedule->due = boundary;
}

/*
 * Asks for a held lease to be confirmed at NOW, before anything else: the
 * machine slept, and its monotonic clock may have stood still meanwhile,
 * so the lease's times can no longer be trusted to say it is valid.
 */
void
dhcp_schedule_verify(
	struct dhcp_schedule *schedule,
	uint64_t now)
{
	/* A lease that is not timed is not refreshed at all. */
	if (schedule->expire_at == 0U)
		return;

	/* The confirmation is the next step, and is due now. */
	schedule->verify = 1;
	schedule->due = now;
}

/*
 * Gives the time of a held lease's next step: its due step, or its end
 * when that comes first.  Returns 0 when it has none.
 */
uint64_t
dhcp_schedule_next(
	const struct dhcp_schedule *schedule)
{
	/* A lease that is not timed has no step. */
	if (schedule->expire_at == 0U)
		return 0;

	/* The end, when nothing comes before it. */
	if (schedule->due == 0U || schedule->due > schedule->expire_at)
		return schedule->expire_at;

	/* Reports when the due step is. */
	return schedule->due;
}

/*
 * Gives the whole seconds a held lease has left at NOW (DHCP_INFINITE for
 * one that never runs out, 0 for one that has run out).
 */
uint32_t
dhcp_schedule_left(
	const struct dhcp_schedule *schedule,
	uint64_t now)
{
	uint64_t seconds;

	/* A lease that is not timed does not run out. */
	if (schedule->expire_at == 0U)
		return DHCP_INFINITE;

	/* A lease past its end has nothing left. */
	if (now >= schedule->expire_at)
		return 0;

	/* The whole seconds to the end, below the infinite value. */
	seconds = (schedule->expire_at - now) / 1000000ULL;
	if (seconds >= DHCP_INFINITE)
		seconds = DHCP_INFINITE - 1U;

	/* Reports the seconds left. */
	return (uint32_t)seconds;
}

/*
 * Builds one DHCP message: TYPE with the transaction XID from the client
 * MAC, CLIENT_ADDRESS as ciaddr, the broadcast flag when BROADCAST, and
 * options 50 (REQUESTED) and 54 (SERVER_IDENTIFIER) when they are not 0.
 */
static int
build_message(
	uint8_t *packet,
	size_t capacity,
	size_t *length,
	uint8_t type,
	uint32_t xid,
	const uint8_t mac[6],
	uint32_t client_address,
	int broadcast,
	uint32_t requested,
	uint32_t server_identifier)
{
	uint8_t value[4];
	static const uint8_t client_prefix = 1;
	static const uint8_t parameters[] = {1, 3, 6, 15, 28, 51, 58, 59, 119};
	uint8_t client[7], max_size[2];
	size_t offset;
	int failed;

	offset = 240;

	/* Refuses a buffer too small for the smallest BOOTP message. */
	if (capacity < 300U || packet == NULL || length == NULL)
		return -1;

	/* Writes the fixed BOOTP header: a request over Ethernet from MAC. */
	memset(packet, 0, capacity);
	packet[0] = 1;
	packet[1] = 1;
	packet[2] = 6;
	write32(packet + 4, xid);
	if (broadcast)
		write16(packet + 10, 0x8000U);
	memcpy(packet + 12, &client_address, 4U);
	memcpy(packet + 28, mac, 6);
	write32(packet + 236, 0x63825363U);

	/* The message type, the client identifier and the parameters asked for. */
	failed = option(packet, capacity, &offset, 53, &type, 1);
	if (failed != 0)
		return -1;
	client[0] = client_prefix;
	memcpy(client + 1, mac, 6);
	failed = option(packet, capacity, &offset, 61, client, sizeof(client));
	if (failed != 0)
		return -1;
	failed = option(packet, capacity, &offset, 55, parameters, sizeof(parameters));
	if (failed != 0)
		return -1;

	/* The largest message the client takes. */
	write16(max_size, 576U);
	failed = option(packet, capacity, &offset, 57, max_size, 2);
	if (failed != 0)
		return -1;

	/* The address asked for, when one is. */
	if (requested != 0U) {
		memcpy(value, &requested, 4U);
		failed = option(packet, capacity, &offset, 50, value, 4);
		if (failed != 0)
			return -1;
	}

	/* The server whose offer is taken, when one is. */
	if (server_identifier != 0U) {
		memcpy(value, &server_identifier, 4U);
		failed = option(packet, capacity, &offset, 54, value, 4);
		if (failed != 0)
			return -1;
	}

	/* Ends the options, and pads the message to the BOOTP minimum. */
	if (offset >= capacity)
		return -1;
	packet[offset++] = 255;
	if (offset < 300U)
		offset = 300U;
	*length = offset;

	/* Succeeded: the message is LENGTH bytes of PACKET. */
	return 0;
}

/* Supports the write32 operation. */
static void
write32(
	uint8_t *p,
	uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* Supports the write16 operation. */
static void
write16(
	uint8_t *p,
	uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

/* Supports the option operation. */
static int
option(
	uint8_t *packet,
	size_t capacity,
	size_t *offset,
	uint8_t code,
	const void *value,
	uint8_t length)
{
	/* Checks the current offset. */
	if (*offset + 2U + length > capacity)
		return -1;
	packet[(*offset)++] = code;
	packet[(*offset)++] = length;
	memcpy(packet + *offset, value, length);
	*offset += length;
	/* Reports successful completion. */
	return 0;
}

/*
 * Reads the options of one AREA of a message into LEASE, and what has to
 * wait for the other areas into TEXTS.  Returns 0, or -1 when an option
 * runs past the area's end.
 */
static int
read_options(
	const uint8_t *area,
	size_t length,
	struct dhcp_lease *lease,
	struct option_texts *texts)
{
	size_t offset;
	uint8_t code;
	uint8_t size;
	unsigned i;

	offset = 0;

	/* Process each remaining element. */
	while (offset < length) {
		code = area[offset++];

		/* Handles the code condition. */
		if (code == 0)
			continue;

		/* Handles the code condition. */
		if (code == 255)
			break;

		/* Checks the current offset. */
		if (offset >= length)
			return -1;
		size = area[offset++];

		/* Checks the current offset. */
		if (offset + size > length)
			return -1;

		/* Dispatch the selected operation case. */
		switch (code) {
		case 1:
			/* Checks the current data size. */
			if (size == 4)
				memcpy(&lease->netmask, area + offset, 4U);
			break;
		case 3:
			/* Process each remaining element. */
			for (i = 0; i + 4U <= size && lease->router_count < 4U;
			     i += 4U) {
				memcpy(&lease->routers[lease->router_count++],
				       area + offset + i, 4U);
			}
			break;
		case 6:
			/* Process each remaining element. */
			for (i = 0; i + 4U <= size && lease->dns_count < 3U;
			     i += 4U) {
				memcpy(&lease->dns_servers[lease->dns_count++],
				       area + offset + i, 4U);
			}
			break;
		case 15:
			/* The domain name, the last one given. */
			texts->domain_name = area + offset;
			texts->domain_length = size;
			break;
		case 28:
			/* Checks the current data size. */
			if (size == 4)
				memcpy(&lease->broadcast, area + offset, 4U);
			break;
		case 51:
			/* Checks the current data size. */
			if (size == 4)
				lease->lease_time = read32(area + offset);
			break;
		case 52:
			/* The areas that hold options of their own. */
			if (size == 1)
				texts->overload = area[offset];
			break;
		case 53:
			/* Checks the current data size. */
			if (size == 1)
				lease->message_type = area[offset];
			break;
		case 54:
			/* Checks the current data size. */
			if (size == 4) {
				memcpy(&lease->server_identifier,
				       area + offset, 4U);
			}
			break;
		case 58:
			/* Checks the current data size. */
			if (size == 4)
				lease->renewal_time = read32(area + offset);
			break;
		case 59:
			/* Checks the current data size. */
			if (size == 4)
				lease->rebinding_time = read32(area + offset);
			break;
		case 119:
			/* The parts of the search list are joined in their order (RFC 3396). */
			if (texts->search_length + size > sizeof(texts->search_data)) {
				texts->search_lost = 1;
				break;
			}

			memcpy(texts->search_data + texts->search_length, area + offset, size);
			texts->search_length += size;
			break;
		default:
			break;
		}
		offset += size;
	}

	/* Succeeded: the whole area is read. */
	return 0;
}

/* Supports the read32 operation. */
static uint32_t
read32(
	const uint8_t *p)
{
	/* Returns the computed result. */
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

/* Appends one "NAME a.b.c.d" line; 0, or -1 when it does not fit. */
static int
record_address(
	char *text,
	size_t capacity,
	size_t *used,
	const char *name,
	uint32_t address)
{
	char dotted[INET_ADDRSTRLEN];
	struct in_addr value;
	const char *written;
	int length;

	/* The address as dotted text. */
	value.s_addr = address;
	written = inet_ntop(AF_INET, &value, dotted, sizeof(dotted));
	if (written == NULL)
		return -1;

	/* The line, when it fits. */
	length = snprintf(text + *used, capacity - *used, "%s %s\n", name, dotted);
	if (length < 0 || (size_t)length >= capacity - *used)
		return -1;
	*used += (size_t)length;

	/* Succeeded: the line is appended. */
	return 0;
}

/* Appends one "NAME number" line; 0, or -1 when it does not fit. */
static int
record_number(
	char *text,
	size_t capacity,
	size_t *used,
	const char *name,
	unsigned long long value)
{
	int length;

	/* The line, when it fits. */
	length = snprintf(text + *used, capacity - *used, "%s %llu\n", name, value);
	if (length < 0 || (size_t)length >= capacity - *used)
		return -1;
	*used += (size_t)length;

	/* Succeeded: the line is appended. */
	return 0;
}

/*
 * Takes one record line into the lease, marking in SEEN the address (1),
 * netmask (2), server (4) and lease length (8) when they come.  An empty
 * line and a name not known are passed over; a value that is not one fails.
 */
static int
record_line(
	const char *line,
	struct dhcp_lease *lease,
	uint64_t *obtained,
	unsigned *seen)
{
	char name[12];
	const char *value;
	struct in_addr address;
	unsigned long long number;
	size_t length;
	size_t field;
	char *end;
	int differs;
	int parsed;

	/* An empty line says nothing. */
	if (line[0] == '\0')
		return 0;

	/* The name runs to the first space, and the value follows it. */
	value = strchr(line, ' ');
	if (value == NULL)
		return -1;
	length = (size_t)(value - line);
	if (length >= sizeof(name))
		return 0;
	memcpy(name, line, length);
	name[length] = '\0';
	value++;

	/* A number's value, for the lines that carry one. */
	errno = 0;
	number = strtoull(value, &end, 10);
	if (errno != 0 || end == value || *end != '\0')
		number = ~0ULL;

	/* An address's value, for the lines that carry one. */
	parsed = inet_pton(AF_INET, value, &address);
	if (parsed != 1)
		address.s_addr = 0;

	/* Finds which of the record's lines this is. */
	for (field = 0; field < sizeof(record_names) / sizeof(record_names[0]); field++) {
		differs = strcmp(name, record_names[field]);
		if (differs == 0)
			break;
	}

	/* A number's line refuses a value that is not one of 32 bits (obtained: 64). */
	if (field <= RECORD_REBIND && number > DHCP_INFINITE)
		return -1;
	if (field == RECORD_OBTAINED && number == ~0ULL)
		return -1;

	/* An address's line refuses a value that is not an address. */
	if (field > RECORD_OBTAINED && field <= RECORD_DNS && parsed != 1)
		return -1;

	/* Stores the value where the name says. */
	switch (field) {
	case RECORD_LEASE:
		lease->lease_time = (uint32_t)number;
		*seen |= 8U;
		break;
	case RECORD_RENEW:
		lease->renewal_time = (uint32_t)number;
		break;
	case RECORD_REBIND:
		lease->rebinding_time = (uint32_t)number;
		break;
	case RECORD_OBTAINED:
		*obtained = (uint64_t)number;
		break;
	case RECORD_ADDRESS:
		lease->address = address.s_addr;
		*seen |= 1U;
		break;
	case RECORD_NETMASK:
		lease->netmask = address.s_addr;
		*seen |= 2U;
		break;
	case RECORD_BROADCAST:
		lease->broadcast = address.s_addr;
		break;
	case RECORD_SERVER:
		lease->server_identifier = address.s_addr;
		*seen |= 4U;
		break;
	case RECORD_ROUTER:
		/* Routers past the fourth are not kept, as dhcp_parse keeps none. */
		if (lease->router_count < 4U)
			lease->routers[lease->router_count++] = address.s_addr;
		break;
	case RECORD_DNS:
		/* Name servers past the third are not kept, as dhcp_parse keeps none. */
		if (lease->dns_count < 3U)
			lease->dns_servers[lease->dns_count++] = address.s_addr;
		break;
	case RECORD_SEARCH:
		/* The search list as dhcp_parse kept it; one too long is not taken. */
		if (strlen(value) < sizeof(lease->search))
			(void)snprintf(lease->search, sizeof(lease->search), "%s", value);
		break;
	default:
		/* A line a later dhcpc may write is passed over. */
		break;
	}

	/* Succeeded: the line is taken. */
	return 0;
}

/*
 * Takes the names of a Domain Search option (RFC 3397: DNS's label form,
 * a name ending in a zero label or in a pointer to an earlier part of the
 * joined data) into SEARCH.  Data that is not well formed gives nothing at
 * all; a name with a label that is not a host name's is left out alone.
 */
static void
search_from_list(
	const uint8_t *data,
	size_t length,
	char *search)
{
	char name[DHCP_NAME_MAX + 2U];
	size_t position;
	size_t cursor;
	size_t next;
	size_t used;
	size_t pointer;
	unsigned label;
	unsigned jumps;
	int jumped;
	int valid;

	/* Each name from where the one before ended. */
	position = 0;
	while (position < length) {
		cursor = position;
		next = 0;
		jumps = 0;
		jumped = 0;
		valid = 1;
		used = 0;
		for (;;) {
			/* Data that ends inside a name is not well formed. */
			if (cursor >= length) {
				search[0] = '\0';
				return;
			}
			label = data[cursor];

			/* The zero label ends the name. */
			if (label == 0U) {
				if (!jumped)
					next = cursor + 1U;
				break;
			}

			/* A pointer, only to an earlier place and bounded in hops, so that it cannot loop. */
			if ((label & 0xc0U) == 0xc0U) {
				if (cursor + 1U >= length) {
					search[0] = '\0';
					return;
				}
				pointer = ((size_t)(label & 0x3fU) << 8) | data[cursor + 1U];
				if (pointer >= cursor) {
					search[0] = '\0';
					return;
				}

				jumps++;
				if (jumps > DHCP_SEARCH_JUMPS_MAX) {
					search[0] = '\0';
					return;
				}
				if (!jumped)
					next = cursor + 2U;
				jumped = 1;
				cursor = pointer;
				continue;
			}

			/* The other two forms of the top bits are not DNS's. */
			if ((label & 0xc0U) != 0U || cursor + 1U + label > length) {
				search[0] = '\0';
				return;
			}

			/* The label, after a dot; a name too long is read to its end and left out. */
			if (used + label + 1U > DHCP_NAME_MAX)
				valid = 0;
			if (valid) {
				if (used != 0U)
					name[used++] = '.';
				memcpy(name + used, data + cursor + 1U, label);
				used += label;
			}
			cursor += 1U + label;
		}

		/* The name, when it is one a resolver can be given. */
		name[used] = '\0';
		if (valid && used != 0U && search_name_valid(name, used))
			search_add(search, name);
		position = next;
	}
}

/*
 * Takes the Domain Name option (RFC 2132 section 3.17) into SEARCH: its
 * text without the NULs some servers end it with, each word of it a name
 * (as a search line of it would give).
 */
static void
search_from_name(
	const uint8_t *value,
	size_t length,
	char *search)
{
	char name[DHCP_NAME_MAX + 2U];
	size_t index;
	size_t used;
	int too_long;

	/* The text without its ending NULs. */
	while (length != 0U && value[length - 1U] == 0U)
		length--;

	/* Each word. */
	used = 0;
	too_long = 0;
	for (index = 0; index <= length; index++) {
		if (index < length && value[index] != ' ' && value[index] != '\t') {
			if (used < DHCP_NAME_MAX + 1U)
				name[used++] = (char)value[index];
			else
				too_long = 1;
			continue;
		}

		/* The end of a word: one ending in a dot loses it. */
		if (used != 0U && name[used - 1U] == '.')
			used--;
		name[used] = '\0';
		if (used != 0U && !too_long && search_name_valid(name, used))
			search_add(search, name);
		used = 0;
		too_long = 0;
	}
}

/*
 * Puts a name at the end of the search list unless it is there (letters'
 * case aside), the list has six, or "search", the list and the name would
 * not fit in a line of 256 bytes.
 */
static void
search_add(
	char *search,
	const char *name)
{
	const char *word;
	size_t used;
	size_t length;
	size_t size;
	unsigned count;

	/* The names there: the same one is not put twice. */
	count = 0;
	word = search;
	while (*word != '\0') {
		size = strcspn(word, " ");
		length = strlen(name);
		if (size == length && strncasecmp(word, name, size) == 0)
			return;
		count++;
		word += size;
		if (*word == ' ')
			word++;
	}

	/* Six at most, and only what fits. */
	used = strlen(search);
	length = strlen(name);
	if (count >= DHCP_SEARCH_NAMES)
		return;
	if (used + (used != 0U ? 1U : 0U) + length >= DHCP_SEARCH_MAX)
		return;

	/* After a space when there are names. */
	if (used != 0U)
		search[used++] = ' ';
	memcpy(search + used, name, length + 1U);
}

/*
 * Tells whether a name may go in resolv.conf: labels of 1 to 63 letters,
 * digits, '-' and '_', 253 characters in all.
 */
static int
search_name_valid(
	const char *name,
	size_t length)
{
	size_t index;
	size_t label;
	unsigned char character;

	/* The whole name's length. */
	if (length == 0U || length > DHCP_NAME_MAX)
		return 0;

	/* Each label, checking every byte including embedded NULs. */
	label = 0;
	for (index = 0; index < length; index++) {
		character = (unsigned char)name[index];
		if (character == '.') {
			if (label == 0U)
				return 0;
			label = 0;
			continue;
		}
		if (!((character >= 'a' && character <= 'z') ||
		    (character >= 'A' && character <= 'Z') ||
		    (character >= '0' && character <= '9') ||
		    character == '-' || character == '_'))
			return 0;
		label++;
		if (label > DHCP_LABEL_MAX)
			return 0;
	}

	/* The last label is not empty. */
	if (label == 0U)
		return 0;

	/* Succeeded: the name is valid. */
	return 1;
}
