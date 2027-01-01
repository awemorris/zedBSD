/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of DHCPv4 domain search parsing (options 15 and 119 in
 * net/dhcp.c) and shared /etc/resolv.conf merging (net/resolvconf.c).
 *
 *   sh tests/resolvconf-host-test.sh
 *
 * Prints "resolvconf-host-test: PASS" at the end.
 */

#include "userland/base/net/dhcp.h"
#include "userland/base/net/resolvconf.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XID 0x11223344U
#define CHECK(cond) check(#cond, (cond) != 0, __LINE__)

/* One forged DHCPv4 packet buffer for testing dhcp_parse. */
struct packet {
	uint8_t bytes[1500];
	size_t length;
};

static const uint8_t client_mac[6] = {0x02, 0, 0, 0, 0, 1};
static unsigned checks;
static unsigned failures;

static void check(const char *name, int cond, int line);
static void packet_start(struct packet *p);
static void packet_option(struct packet *p, uint8_t code, const void *value, size_t size);
static void packet_end(struct packet *p);
static void test_option_overload(void);
static int parse_packet(struct packet *p, struct dhcp_lease *lease);
static size_t encode_names(const char *list, uint8_t *out);
static int merge_text(const char *current, const struct resolvconf_part *before, unsigned before_count, const struct resolvconf_part *after, enum resolvconf_place place, const char *head, const char *default_head, char *out, size_t cap, struct resolvconf_result *result);
static void make_part(struct resolvconf_part *p, const char *s1, const char *s2, const char *s3, const char *search);
static void test_dhcp_options(void);
static void test_dhcp_truncation_and_pointers(void);
static void test_dhcp_control_chars(void);
static void test_resolvconf_merge(void);
static void test_resolvconf_withdraw(void);
static void test_resolvconf_part_record(void);
static void test_resolvconf_part_add(void);

/* Tests options that the server moved into the file and sname fields (option 52). */
static void
test_option_overload(void)
{
	static const uint8_t both = 3;
	static const uint8_t file_only = 1;
	static const uint8_t mask[4] = {255, 255, 255, 0};
	static const uint8_t router[4] = {192, 0, 2, 1};
	static const uint8_t server[4] = {192, 0, 2, 53};
	struct dhcp_lease lease;
	struct packet p;

	/* The file field holds the router, and the server name's field a name server. */
	packet_start(&p);
	packet_option(&p, 52, &both, 1);
	packet_option(&p, 1, mask, sizeof(mask));
	packet_end(&p);
	p.bytes[108] = 3;
	p.bytes[109] = 4;
	memcpy(p.bytes + 110, router, sizeof(router));
	p.bytes[114] = 255;
	p.bytes[44] = 6;
	p.bytes[45] = 4;
	memcpy(p.bytes + 46, server, sizeof(server));
	p.bytes[50] = 255;
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(memcmp(&lease.netmask, mask, sizeof(mask)) == 0);
	CHECK(lease.router_count == 1 && memcmp(&lease.routers[0], router, sizeof(router)) == 0);
	CHECK(lease.dns_count == 1 && memcmp(&lease.dns_servers[0], server, sizeof(server)) == 0);

	/* The server name's field is a name when only the file field is lent. */
	memcpy(p.bytes + 240 + 3 + 2, &file_only, 1);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(lease.router_count == 1 && lease.dns_count == 0);

	/* An option that runs past the lent field refuses the message. */
	p.bytes[109] = 200;
	CHECK(parse_packet(&p, &lease) != 0);
}

int
main(void)
{
	test_dhcp_options();
	test_dhcp_truncation_and_pointers();
	test_dhcp_control_chars();
	test_option_overload();
	test_resolvconf_merge();
	test_resolvconf_withdraw();
	test_resolvconf_part_record();
	test_resolvconf_part_add();

	printf("resolvconf-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("resolvconf-host-test: FAIL\n");
		return 1;
	}
	printf("resolvconf-host-test: PASS\n");
	return 0;
}

/* Records one assertion outcome and prints failures immediately. */
static void
check(
	const char *name,
	int cond,
	int line)
{
	checks++;
	if (!cond) {
		failures++;
		printf("FAIL line %d: %s\n", line, name);
	}
}

/* Initializes a minimal DHCPACK reply header. */
static void
packet_start(
	struct packet *p)
{
	memset(p, 0, sizeof(*p));
	p->bytes[0] = 2;
	p->bytes[1] = 1;
	p->bytes[2] = 6;
	p->bytes[4] = 0x11;
	p->bytes[5] = 0x22;
	p->bytes[6] = 0x33;
	p->bytes[7] = 0x44;
	p->bytes[16] = 192;
	p->bytes[17] = 0;
	p->bytes[18] = 2;
	p->bytes[19] = 10;
	memcpy(p->bytes + 28, client_mac, 6);
	p->bytes[236] = 0x63;
	p->bytes[237] = 0x82;
	p->bytes[238] = 0x53;
	p->bytes[239] = 0x63;
	p->length = 240;
	p->bytes[p->length++] = 53;
	p->bytes[p->length++] = 1;
	p->bytes[p->length++] = DHCP_ACK;
}

/* Appends one DHCP option TLV to P. */
static void
packet_option(
	struct packet *p,
	uint8_t code,
	const void *value,
	size_t size)
{
	p->bytes[p->length++] = code;
	p->bytes[p->length++] = (uint8_t)size;
	memcpy(p->bytes + p->length, value, size);
	p->length += size;
}

/* Appends the DHCP end option. */
static void
packet_end(
	struct packet *p)
{
	p->bytes[p->length++] = 255;
}

/* Parses P using dhcp_parse. */
static int
parse_packet(
	struct packet *p,
	struct dhcp_lease *lease)
{
	return dhcp_parse(p->bytes, p->length, XID, client_mac, lease);
}

/* Encodes space-separated names as uncompressed DNS wire labels. */
static size_t
encode_names(
	const char *list,
	uint8_t *out)
{
	size_t n;
	const char *p;
	const char *end;
	const char *label;
	const char *dot;

	n = 0;
	p = list;
	while (*p != '\0') {
		end = p;
		while (*end != '\0' && *end != ' ')
			end++;
		label = p;
		while (label < end) {
			dot = label;
			while (dot < end && *dot != '.')
				dot++;
			out[n++] = (uint8_t)(dot - label);
			memcpy(out + n, label, (size_t)(dot - label));
			n += (size_t)(dot - label);
			label = dot < end ? dot + 1 : dot;
		}
		out[n++] = 0;
		p = *end != '\0' ? end + 1 : end;
	}
	return n;
}

/* Convenience wrapper around resolvconf_merge for string inputs. */
static int
merge_text(
	const char *current,
	const struct resolvconf_part *before,
	unsigned before_count,
	const struct resolvconf_part *after,
	enum resolvconf_place place,
	const char *head,
	const char *default_head,
	char *out,
	size_t cap,
	struct resolvconf_result *result)
{
	struct resolvconf_change change;

	memset(&change, 0, sizeof(change));
	change.before = before;
	change.before_count = before_count;
	change.after = after;
	change.place = place;
	change.head = head;
	change.default_head = default_head;
	return resolvconf_merge(current, strlen(current), &change, out, cap, result);
}

/* Populates a resolvconf_part from up to three server strings and a search list. */
static void
make_part(
	struct resolvconf_part *p,
	const char *s1,
	const char *s2,
	const char *s3,
	const char *search)
{
	memset(p, 0, sizeof(*p));
	if (s1 != NULL)
		(void)snprintf(p->servers[p->server_count++], RESOLVCONF_SERVER_TEXT, "%s", s1);
	if (s2 != NULL)
		(void)snprintf(p->servers[p->server_count++], RESOLVCONF_SERVER_TEXT, "%s", s2);
	if (s3 != NULL)
		(void)snprintf(p->servers[p->server_count++], RESOLVCONF_SERVER_TEXT, "%s", s3);
	if (search != NULL)
		(void)snprintf(p->search, sizeof(p->search), "%s", search);
}

/* Tests PRL, option 119, option 15, and lease record round-trip. */
static void
test_dhcp_options(void)
{
	static const uint8_t ex[] = {
		3, 'e', 'n', 'g', 5, 'a', 'p', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0,
		9, 'm', 'a', 'r', 'k', 'e', 't', 'i', 'n', 'g', 0xc0, 0x04
	};
	static const uint8_t bad_fwd[] = {3, 'f', 'o', 'o', 0xc0, 0x06, 3, 'b', 'a', 'r', 0};
	static const uint8_t loop_ptr[] = {0xc0, 0x00};
	static const uint8_t cut_name[] = {3, 'a', 'b', 'c', 3, 'd', 'e'};
	static const uint8_t res_bits[] = {0x41, 'a', 0};
	struct packet p;
	struct dhcp_lease lease;
	struct dhcp_lease other;
	uint8_t data[600];
	uint8_t built[600];
	char list[700];
	char l63[64];
	char name[300];
	char text[1024];
	size_t n;
	size_t built_length;
	size_t i;
	size_t j;
	uint64_t obtained;
	int has6;
	int has15;
	int has119;

	/* Parameter Request List includes options 6, 15, and 119. */
	has6 = 0;
	has15 = 0;
	has119 = 0;
	CHECK(dhcp_build(built, sizeof(built), &built_length, DHCP_DISCOVER, XID, client_mac, 0, 0) == 0);
	for (i = 240; i + 2 < built_length && built[i] != 255;) {
		if (built[i] == 0) {
			i++;
			continue;
		}
		if (built[i] == 55) {
			for (j = 0; j < built[i + 1]; j++) {
				if (built[i + 2 + j] == 6)
					has6 = 1;
				if (built[i + 2 + j] == 15)
					has15 = 1;
				if (built[i + 2 + j] == 119)
					has119 = 1;
			}
		}
		i += 2U + built[i + 1];
	}
	CHECK(has6);
	CHECK(has15);
	CHECK(has119);

	/* Option 119 uncompressed names. */
	packet_start(&p);
	n = encode_names("example.com sub.example.com", data);
	packet_option(&p, 119, data, n);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "example.com sub.example.com") == 0);

	/* Option 119 compressed and split across two options (RFC 3396 / RFC 3397). */
	packet_start(&p);
	packet_option(&p, 119, ex, sizeof(ex));
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "eng.apple.com marketing.apple.com") == 0);

	packet_start(&p);
	packet_option(&p, 119, ex, 10);
	packet_option(&p, 1, "\xff\xff\xff\x00", 4);
	packet_option(&p, 119, ex + 10, sizeof(ex) - 10);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "eng.apple.com marketing.apple.com") == 0);

	/* Forward pointer discards option 119 and falls back to option 15. */
	packet_start(&p);
	packet_option(&p, 119, bad_fwd, sizeof(bad_fwd));
	packet_option(&p, 15, "home.lan", 8);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "home.lan") == 0);

	/* Self pointer, truncated data, and reserved label types are discarded. */
	packet_start(&p);
	packet_option(&p, 119, loop_ptr, sizeof(loop_ptr));
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && lease.search[0] == '\0');

	packet_start(&p);
	packet_option(&p, 119, cut_name, sizeof(cut_name));
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && lease.search[0] == '\0');

	packet_start(&p);
	packet_option(&p, 119, res_bits, sizeof(res_bits));
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && lease.search[0] == '\0');

	/* Invalid character drops only that name. */
	packet_start(&p);
	n = encode_names("good.example b@d.example ok.example", data);
	packet_option(&p, 119, data, n);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "good.example ok.example") == 0);

	/* Case-insensitive duplicates and more than six domains. */
	packet_start(&p);
	n = encode_names("a.x b.x A.X c.x d.x e.x f.x g.x", data);
	packet_option(&p, 119, data, n);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "a.x b.x c.x d.x e.x f.x") == 0);

	/* Long names that overflow the 256-byte line are skipped; a later short one fits. */
	memset(l63, 'a', 63);
	l63[63] = '\0';
	(void)snprintf(list, sizeof(list), "%s.%s.%s.x %s.%s.%s.y %s.%s.%s.z s.x",
		       l63, l63, l63, l63, l63, l63, l63, l63, l63);
	packet_start(&p);
	n = encode_names(list, data);
	for (i = 0; i < n; i += 255)
		packet_option(&p, 119, data + i, n - i > 255 ? 255 : n - i);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strlen(lease.search) < DHCP_SEARCH_MAX && strstr(lease.search, "s.x") != NULL);

	/* 253-char name does not fit in a 256-byte "search ..." line; 240-char name does. */
	memset(name, 'b', sizeof(name));
	name[63] = '.';
	name[127] = '.';
	name[191] = '.';
	name[253] = '\0';
	packet_start(&p);
	n = encode_names(name, data);
	packet_option(&p, 119, data, 255);
	packet_option(&p, 119, data + 255, n - 255);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && lease.search[0] == '\0');

	name[240] = '\0';
	packet_start(&p);
	n = encode_names(name, data);
	packet_option(&p, 119, data, n);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && strlen(lease.search) == 240);

	/* Option 15 handling and precedence of option 119 over 15. */
	packet_start(&p);
	packet_option(&p, 15, "home.lan.\0", 10);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && strcmp(lease.search, "home.lan") == 0);

	packet_start(&p);
	packet_option(&p, 15, "corp.example lab.example", 24);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && strcmp(lease.search, "corp.example lab.example") == 0);

	packet_start(&p);
	packet_option(&p, 15, "bad_dom@in", 10);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && lease.search[0] == '\0');

	packet_start(&p);
	packet_option(&p, 15, "home.lan", 8);
	n = encode_names("corp.example", data);
	packet_option(&p, 119, data, n);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && strcmp(lease.search, "corp.example") == 0);

	/* Record format/parse round-trip and backward compatibility without search. */
	memset(&lease, 0, sizeof(lease));
	lease.address = htonl(0xc000020aU);
	lease.netmask = htonl(0xffffff00U);
	lease.broadcast = htonl(0xc00002ffU);
	lease.server_identifier = htonl(0xc0000201U);
	lease.lease_time = 3600;
	lease.router_count = 1;
	lease.routers[0] = htonl(0xc0000201U);
	lease.dns_count = 3;
	lease.dns_servers[0] = htonl(0xc0000235U);
	lease.dns_servers[1] = htonl(0x08080808U);
	lease.dns_servers[2] = htonl(0x01010101U);
	memset(l63, 'c', 63);
	l63[63] = '\0';
	(void)snprintf(lease.search, sizeof(lease.search), "%s.%s.%s.d e.f", l63, l63, l63);
	CHECK(dhcp_record_format(text, sizeof(text), &lease, 1767225601ULL) > 0);
	CHECK(dhcp_record_parse(text, &other, &obtained) == 0);
	CHECK(strcmp(other.search, lease.search) == 0);
	CHECK(dhcp_lease_same(&lease, &other));
	other.search[0] = '\0';
	CHECK(!dhcp_lease_same(&lease, &other));
	CHECK(dhcp_record_parse(
	    "address 192.0.2.10\nnetmask 255.255.255.0\nserver 192.0.2.1\nlease 3600\ndns 192.0.2.53\n",
	    &other,
	    &obtained) == 0 && other.search[0] == '\0' && other.dns_count == 1);
}

/* Tests option 119 truncation at every length and pointer chain depth limits. */
static void
test_dhcp_truncation_and_pointers(void)
{
	static const uint8_t full[] = {
		3, 'e', 'n', 'g', 5, 'a', 'p', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0,
		9, 'm', 'a', 'r', 'k', 'e', 't', 'i', 'n', 'g', 0xc0, 0x04
	};
	struct packet p;
	struct dhcp_lease lease;
	uint8_t chain[400];
	size_t cut;
	size_t pos;
	size_t prev;
	size_t cur;
	size_t i;

	/* Every truncated prefix of a compressed 119 option parses cleanly without partial garbage. */
	for (cut = 0; cut < sizeof(full); cut++) {
		packet_start(&p);
		if (cut > 0U)
			packet_option(&p, 119, full, cut);
		packet_end(&p);
		CHECK(parse_packet(&p, &lease) == 0);
		if (cut == 15U)
			CHECK(strcmp(lease.search, "eng.apple.com") == 0);
		else
			CHECK(lease.search[0] == '\0');
	}

	/* A valid multi-hop pointer chain (2 hops) succeeds. */
	pos = 0;
	chain[pos++] = 3;
	memcpy(chain + pos, "com", 3);
	pos += 3;
	chain[pos++] = 0;
	prev = pos;
	chain[pos++] = 4;
	memcpy(chain + pos, "corp", 4);
	pos += 4;
	chain[pos++] = 0xc0;
	chain[pos++] = 0x00;
	chain[pos++] = 3;
	memcpy(chain + pos, "lab", 3);
	pos += 3;
	chain[pos++] = 0xc0;
	chain[pos++] = (uint8_t)prev;
	packet_start(&p);
	packet_option(&p, 119, chain, pos);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "com corp.com lab.corp.com") == 0);

	/* An excessive pointer chain (> 128 hops) discards option 119. */
	pos = 0;
	chain[pos++] = 1;
	chain[pos++] = 'a';
	chain[pos++] = 0;
	prev = 0;
	for (i = 0; i < 130; i++) {
		cur = pos;
		chain[pos++] = (uint8_t)(0xc0U | (prev >> 8));
		chain[pos++] = (uint8_t)(prev & 0xffU);
		prev = cur;
	}
	packet_start(&p);
	for (i = 0; i < pos; i += 255)
		packet_option(&p, 119, chain + i, pos - i > 255 ? 255 : pos - i);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(lease.search[0] == '\0');
}

/* Tests rejection of newlines, whitespace, NULs, and control characters in domain names. */
static void
test_dhcp_control_chars(void)
{
	static const uint8_t opt119_nl[] = {
		4, 'g', 'o', 'o', 'd', 0,
		5, 'b', '\n', 'a', 'd', '1', 0,
		5, 'b', ' ', 'a', 'd', '2', 0,
		5, 'b', '\x01', 'a', 'd', '3', 0,
		5, 'b', '\0', 'a', 'd', '4', 0,
		5, 'b', '\x7f', 'a', 'd', '5', 0
	};
	struct packet p;
	struct dhcp_lease lease;
	struct resolvconf_part dirty;
	struct resolvconf_result res;
	char out[RESOLVCONF_FILE_MAX];
	int status;

	/* Option 119 drops every label with newline, space, NUL, or control chars. */
	packet_start(&p);
	packet_option(&p, 119, opt119_nl, sizeof(opt119_nl));
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "good") == 0);

	/* Option 15 drops words with embedded NUL, newline, CR, or control chars. */
	packet_start(&p);
	packet_option(&p, 15, "bad\nnameserver bad\x01.lan ok.lan", 30);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0);
	CHECK(strcmp(lease.search, "ok.lan") == 0);

	packet_start(&p);
	packet_option(&p, 15, "bad\0hidden", 10);
	packet_end(&p);
	CHECK(parse_packet(&p, &lease) == 0 && lease.search[0] == '\0');

	/* Direct resolvconf_merge refuses to inject newlines or control chars into search or servers. */
	memset(&dirty, 0, sizeof(dirty));
	(void)snprintf(dirty.search, sizeof(dirty.search), "good.lan bad\nevil.lan bad\x01.lan bad\x7f.lan");
	(void)snprintf(dirty.servers[0], RESOLVCONF_SERVER_TEXT, "192.0.2.1\nsearch evil");
	dirty.server_count = 1U;
	status = merge_text("", NULL, 0U, &dirty, RESOLVCONF_FIRST, "# Generated by dhcpc for em0", NULL, out, sizeof(out), &res);
	CHECK(status == 1);
	CHECK(strstr(out, "evil") == NULL);
	CHECK(strcmp(out, "# Generated by dhcpc for em0\nsearch good.lan\n") == 0);
}

/* Tests resolvconf_merge behavior across dual-stack, release, empty lease, and size limits. */
static void
test_resolvconf_merge(void)
{
	static char huge[RESOLVCONF_FILE_MAX + 64U];
	char out[RESOLVCONF_FILE_MAX + 1024U];
	char cur[RESOLVCONF_FILE_MAX + 1024U];
	char again[RESOLVCONF_FILE_MAX + 1024U];
	char longs[600];
	char l63[64];
	char owner[32];
	struct resolvconf_change empty_change;
	struct resolvconf_result r;
	struct resolvconf_part v4;
	struct resolvconf_part v4old;
	struct resolvconf_part ra;
	struct resolvconf_part none;
	struct resolvconf_part owned;
	struct resolvconf_part now;
	struct resolvconf_part leases[2];
	uint32_t servers[3];
	const char *dual;
	const char *v4file;
	const char *line;
	size_t linelen;
	int s;

	memset(&none, 0, sizeof(none));

	/* DHCPv4 renew onto a file with RA servers and DNSSL keeps v6 entries and orders v4 first. */
	dual =
	    "# Generated by dhcpc for em0\n"
	    "search v6.example\n"
	    "nameserver 192.0.2.53\n"
	    "nameserver 2001:db8::53\n";
	make_part(&v4old, "192.0.2.53", NULL, NULL, NULL);
	make_part(&v4, "192.0.2.54", NULL, NULL, "home.example");
	s = merge_text(dual, &v4old, 1, &v4, RESOLVCONF_FIRST, "# Generated by dhcpc for em0", NULL, out, sizeof(out), &r);
	CHECK(s == 1);
	CHECK(strstr(out, "nameserver 2001:db8::53\n") != NULL);
	CHECK(strstr(out, "192.0.2.53\n") == NULL);
	CHECK(strstr(out, "search home.example v6.example\n") != NULL);
	CHECK(strstr(out, "nameserver 192.0.2.54\nnameserver 2001:db8::53\n") != NULL);

	/* Re-applying identical configuration reports 0 (unchanged). */
	(void)snprintf(again, sizeof(again), "%s", out);
	s = merge_text(again, &v4, 1, &v4, RESOLVCONF_FIRST, "# Generated by dhcpc for em0", NULL, out, sizeof(out), &r);
	CHECK(s == 0);

	/* RA/DHCPv6 (AFTER) onto a v4 file with search appends its domain and tracks only its own. */
	v4file =
	    "# Generated by dhcpc for em0\n"
	    "search home.example\n"
	    "nameserver 192.0.2.54\n";
	make_part(&ra, "2001:db8::53", NULL, NULL, "v6.example home.example");
	s = merge_text(v4file, &none, 1, &ra, RESOLVCONF_AFTER, NULL, "# Generated by networkd", out, sizeof(out), &r);
	CHECK(s == 1);
	CHECK(strstr(out, "search home.example v6.example\n") != NULL);
	CHECK(strncmp(out, "# Generated by dhcpc for em0\n", 29) == 0);
	CHECK(strcmp(r.owned.search, "v6.example") == 0);
	CHECK(r.owned.server_count == 1 && strcmp(r.owned.servers[0], "2001:db8::53") == 0);

	/* Withdrawing RA removes only RA entries; shared domain stays for v4. */
	owned = r.owned;
	(void)snprintf(cur, sizeof(cur), "%s", out);
	s = merge_text(cur, &owned, 1, &none, RESOLVCONF_AFTER, NULL, "# Generated by networkd", out, sizeof(out), &r);
	now = r.owned;
	CHECK(s == 1);
	CHECK(strcmp(out, v4file) == 0);
	CHECK(resolvconf_part_empty(&now));

	/* Releasing v4 keeps v6 entries and neutralizes the header; releasing v4 alone marks empty. */
	{
		const char *cur_dual =
		    "# Generated by dhcpc for em0\n"
		    "search home.example v6.example\n"
		    "nameserver 192.0.2.54\n"
		    "nameserver 2001:db8::53\n";
		s = merge_text(cur_dual, &v4, 1, NULL, RESOLVCONF_FIRST, "# Generated by dhcpc", NULL, out, sizeof(out), &r);
		CHECK(s == 1);
		CHECK(strcmp(out, "# Generated by dhcpc\nsearch v6.example\nnameserver 2001:db8::53\n") == 0);
		CHECK(!r.empty);
		s = merge_text(v4file, &v4, 1, NULL, RESOLVCONF_FIRST, "# Generated by dhcpc", NULL, out, sizeof(out), &r);
		CHECK(s == 1 && r.empty);
	}

	/* Lease with neither servers nor search produces an empty part and clears prior v4 entries. */
	resolvconf_part_ipv4(&none, NULL, 0U, "");
	CHECK(resolvconf_part_empty(&none));
	s = merge_text(v4file, &v4, 1, NULL, RESOLVCONF_FIRST, "# Generated by dhcpc", NULL, out, sizeof(out), &r);
	CHECK(s == 1 && r.empty);

	/* domain and search lines: last one wins, all consumed into one search line; options and comments stay. */
	{
		const char *cur_opts =
		    "# my file\n"
		    "domain old.example\n"
		    "options ndots:2\n"
		    "; a comment\n"
		    "search a.example b.example\n"
		    "nameserver 198.51.100.1\n";
		const char *cur2 = "search a.example\ndomain only.example\n";

		make_part(&v4, "198.51.100.2", NULL, NULL, "c.example");
		s = merge_text(cur_opts, NULL, 0, &v4, RESOLVCONF_FIRST, "# Generated by dhcpc for re0", NULL, out, sizeof(out), &r);
		CHECK(strstr(out, "search c.example a.example b.example\n") != NULL && strstr(out, "old.example") == NULL);
		CHECK(strstr(out, "options ndots:2\n") != NULL);
		CHECK(strstr(out, "; a comment\n") != NULL);
		CHECK(strstr(strstr(out, "search ") + 1, "search ") == NULL);
		s = merge_text(cur2, NULL, 0, &none, RESOLVCONF_AFTER, NULL, NULL, out, sizeof(out), &r);
		CHECK(strcmp(out, "search only.example\n") == 0);
	}

	/* Six domains max and 256-byte line limit. */
	make_part(&ra, NULL, NULL, NULL, "f.x g.x h.x");
	s = merge_text("search a.x b.x c.x d.x e.x\n", &none, 1, &ra, RESOLVCONF_AFTER, NULL, NULL, out, sizeof(out), &r);
	CHECK(strstr(out, "search a.x b.x c.x d.x e.x f.x\n") != NULL);
	CHECK(strcmp(r.owned.search, "f.x") == 0);

	memset(l63, 'q', 63);
	l63[63] = '\0';
	(void)snprintf(longs, sizeof(longs), "search %s.%s.%s.x\n", l63, l63, l63);
	make_part(&ra, NULL, NULL, NULL, "zz.example");
	s = merge_text(longs, &none, 1, &ra, RESOLVCONF_AFTER, NULL, NULL, out, sizeof(out), &r);
	line = strstr(out, "search ");
	linelen = strcspn(line, "\n") + 1U;
	CHECK(linelen <= RESOLVCONF_LINE);

	/* Three servers max; FIRST pushes others down. */
	make_part(&v4, "192.0.2.1", "192.0.2.2", NULL, NULL);
	s = merge_text("nameserver 2001:db8::1\nnameserver 2001:db8::2\nnameserver 2001:db8::3\n",
		       NULL, 0, &v4, RESOLVCONF_FIRST, "# Generated by dhcpc for em0", NULL, out, sizeof(out), &r);
	CHECK(strcmp(out, "# Generated by dhcpc for em0\nnameserver 192.0.2.1\nnameserver 192.0.2.2\nnameserver 2001:db8::1\n") == 0);

	/* Case and trailing dot are treated as the same domain. */
	make_part(&ra, NULL, NULL, NULL, "home.example");
	s = merge_text("search Home.Example.\n", &none, 1, &ra, RESOLVCONF_AFTER, NULL, NULL, out, sizeof(out), &r);
	CHECK(strstr(out, "search Home.Example\n") != NULL && r.owned.search[0] == '\0');

	/* Lines of 1024 bytes or more are dropped. */
	memset(cur, 'x', 1100);
	memcpy(cur, "options ", 8);
	cur[1100] = '\n';
	strcpy(cur + 1101, "nameserver 10.1.1.1\n");
	s = merge_text(cur, NULL, 0, NULL, RESOLVCONF_AFTER, NULL, NULL, out, sizeof(out), &r);
	CHECK(strcmp(out, "nameserver 10.1.1.1\n") == 0);

	/* Small output capacity and >8 KiB input return -1. */
	make_part(&v4, "192.0.2.1", NULL, NULL, "a.example");
	s = merge_text("", NULL, 0, &v4, RESOLVCONF_FIRST, "# Generated by dhcpc for em0", NULL, out, 20, &r);
	CHECK(s == -1);

	memset(huge, '#', sizeof(huge) - 1U);
	huge[sizeof(huge) - 1U] = '\0';
	for (linelen = 900U; linelen < sizeof(huge) - 1U; linelen += 900U)
		huge[linelen] = '\n';
	memset(&empty_change, 0, sizeof(empty_change));
	s = resolvconf_merge(huge, sizeof(huge) - 1U, &empty_change, out, RESOLVCONF_FILE_MAX, &r);
	CHECK(s == -1);

	/* Owner parsing. */
	CHECK(resolvconf_dhcp_owner("# Generated by dhcpc for em0\nx\n", 31, owner, sizeof(owner)) == 1 &&
	      strcmp(owner, "em0") == 0);
	CHECK(resolvconf_dhcp_owner("# Generated by dhcpc -6 for em0\n", 32, owner, sizeof(owner)) == 0);
	CHECK(resolvconf_dhcp_owner("# Generated by networkd\n", 24, owner, sizeof(owner)) == 0);
	CHECK(resolvconf_dhcp_owner("# Generated by dhcpc\n", 21, owner, sizeof(owner)) == 0);
	CHECK(resolvconf_dhcp_owner("# Generated by dhcpc for em0\tbad\n", 33, owner, sizeof(owner)) == 0);

	/* Swapping preferred v4 interface replaces old v4 while keeping v6. */
	{
		const char *cur_pref =
		    "# Generated by dhcpc for em1\n"
		    "search lab.example v6.example\n"
		    "nameserver 198.51.100.53\n"
		    "nameserver 2001:db8::53\n";
		make_part(&leases[0], "192.0.2.53", NULL, NULL, "home.example");
		make_part(&leases[1], "198.51.100.53", NULL, NULL, "lab.example");
		s = merge_text(cur_pref, leases, 2, &leases[0], RESOLVCONF_FIRST,
			       "# Generated by dhcpc for em0", NULL, out, sizeof(out), &r);
		CHECK(strcmp(out,
		    "# Generated by dhcpc for em0\nsearch home.example v6.example\nnameserver 192.0.2.53\nnameserver 2001:db8::53\n") == 0);
	}

	/* IPv4 part deduplicates and skips 0.0.0.0. */
	servers[0] = htonl(0xc0000235U);
	servers[1] = htonl(0xc0000235U);
	servers[2] = 0U;
	resolvconf_part_ipv4(&v4, servers, 3, "a.example");
	CHECK(v4.server_count == 1 && strcmp(v4.servers[0], "192.0.2.53") == 0 &&
	      strcmp(v4.search, "a.example") == 0);
}

/* Tests taking an ended lease's entries out of the file. */
static void
test_resolvconf_withdraw(void)
{
	static const char v4_only[] =
	    "# Generated by dhcpc for wlan0\n"
	    "search home.example\n"
	    "nameserver 192.0.2.53\n";
	static const char dual[] =
	    "# Generated by dhcpc for wlan0\n"
	    "search home.example v6.example\n"
	    "nameserver 192.0.2.53\n"
	    "nameserver fe80::1%wlan0\n";
	static const char wired[] =
	    "# Generated by dhcpc for em0\n"
	    "nameserver 192.0.2.53\n";
	static const char fixed[] =
	    "# Generated by networkd\n"
	    "nameserver 192.0.2.53\n";
	static const char options[] =
	    "# Generated by dhcpc for wlan0\n"
	    "options ndots:2\n"
	    "nameserver 192.0.2.53\n";
	struct resolvconf_part lease;
	struct resolvconf_part none;
	char out[512];
	int empty;
	int status;

	/* The lease's own file goes whole. */
	make_part(&lease, "192.0.2.53", NULL, NULL, "home.example");
	memset(&none, 0, sizeof(none));
	status = resolvconf_withdraw(v4_only, strlen(v4_only), "wlan0", &lease, out, sizeof(out), &empty);
	CHECK(status == 1 && empty == 1);

	/* What the advertisements added stays, under a first line that names no interface. */
	status = resolvconf_withdraw(dual, strlen(dual), "wlan0", &lease, out, sizeof(out), &empty);
	CHECK(status == 1 && empty == 0);
	CHECK(strcmp(out, "# Generated by dhcpc\nsearch v6.example\nnameserver fe80::1%wlan0\n") == 0);

	/* A file left without the lease's entries is not changed again. */
	memcpy(out + 256, out, 256);
	status = resolvconf_withdraw(out + 256, strlen(out + 256), "wlan0", &lease, out, 256, &empty);
	CHECK(status == 0 && empty == 0);

	/* Another interface's file, and servers set by hand, are left alone though the address is the same. */
	status = resolvconf_withdraw(wired, strlen(wired), "wlan0", &lease, out, sizeof(out), &empty);
	CHECK(status == 0 && empty == 0);
	status = resolvconf_withdraw(fixed, strlen(fixed), "wlan0", &lease, out, sizeof(out), &empty);
	CHECK(status == 0 && empty == 0);

	/* A lease that gave nothing, and no file. */
	status = resolvconf_withdraw(v4_only, strlen(v4_only), "wlan0", &none, out, sizeof(out), &empty);
	CHECK(status == 0 && empty == 0);
	status = resolvconf_withdraw("", 0, "wlan0", &lease, out, sizeof(out), &empty);
	CHECK(status == 0 && empty == 0);

	/* A setting of the administrator's keeps the file. */
	status = resolvconf_withdraw(options, strlen(options), "wlan0", &lease, out, sizeof(out), &empty);
	CHECK(status == 1 && empty == 0);
	CHECK(strcmp(out, "# Generated by dhcpc\noptions ndots:2\n") == 0);

	/* No room for the text. */
	status = resolvconf_withdraw(dual, strlen(dual), "wlan0", &lease, out, 16, &empty);
	CHECK(status == -1);
}

/* Tests a part written as a record's lines and read back. */
static void
test_resolvconf_part_record(void)
{
	struct resolvconf_part part;
	struct resolvconf_part read;
	char text[RESOLVCONF_PART_TEXT];
	char line[RESOLVCONF_PART_LINE];
	char *start;
	char *end;
	int status;

	/* Two servers and two domains. */
	make_part(&part, "2001:db8::53", "fe80::1%wlan0", NULL, "a.example b.example");
	status = resolvconf_part_format(&part, text, sizeof(text));
	CHECK(status == 0);
	CHECK(strcmp(text, "dns 2001:db8::53\ndns fe80::1%wlan0\nsearch a.example b.example\n") == 0);

	/* Read back a line at a time, among lines that are not its own. */
	memset(&read, 0, sizeof(read));
	resolvconf_part_line(&read, "mode stateful");
	resolvconf_part_line(&read, "server 0001");
	for (start = text; *start != '\0'; start = end + 1) {
		end = strchr(start, '\n');
		*end = '\0';
		resolvconf_part_line(&read, start);
	}

	CHECK(memcmp(&read, &part, sizeof(read)) == 0);

	/* An empty value, a server too long, and a fourth server change nothing. */
	resolvconf_part_line(&read, "dns ");
	memset(line, '1', sizeof(line));
	memcpy(line, "dns ", 4);
	line[4 + RESOLVCONF_SERVER_TEXT] = '\0';
	resolvconf_part_line(&read, line);
	CHECK(read.server_count == 2);
	resolvconf_part_line(&read, "dns 2001:db8::54");
	resolvconf_part_line(&read, "dns 2001:db8::55");
	CHECK(read.server_count == 3 && strcmp(read.servers[2], "2001:db8::54") == 0);

	/* The fullest part fits the text, and one byte less is refused. */
	memset(&part, 0, sizeof(part));
	for (part.server_count = 0; part.server_count < RESOLVCONF_SERVERS; part.server_count++)
		memset(part.servers[part.server_count], '1', RESOLVCONF_SERVER_TEXT - 1U);
	memset(part.search, 'a', sizeof(part.search) - 1U);
	status = resolvconf_part_format(&part, text, sizeof(text));
	CHECK(status == 0);
	status = resolvconf_part_format(&part, line, sizeof(line));
	CHECK(status == -1);

	/* Nothing is no text. */
	memset(&part, 0, sizeof(part));
	status = resolvconf_part_format(&part, text, sizeof(text));
	CHECK(status == 0 && text[0] == '\0');
}

/* Tests one source's servers and domains added after another's. */
static void
test_resolvconf_part_add(void)
{
	struct resolvconf_part part;
	struct resolvconf_part more;

	/* Added once, three servers at most. */
	make_part(&part, "2001:db8::1", "2001:db8::2", NULL, "a.example");
	make_part(&more, "2001:db8::2", "2001:db8::3", "2001:db8::4", "A.example b.example");
	resolvconf_part_add(&part, &more);
	CHECK(part.server_count == 3 && strcmp(part.servers[2], "2001:db8::3") == 0);
	CHECK(strcmp(part.search, "a.example b.example") == 0);

	/* To an empty part. */
	memset(&part, 0, sizeof(part));
	resolvconf_part_add(&part, &more);
	CHECK(part.server_count == 3 && strcmp(part.search, "A.example b.example") == 0);

	/* A domain that does not fit is left out, and a shorter one after it is taken. */
	memset(&part, 0, sizeof(part));
	memset(part.search, 'x', 240);
	make_part(&more, NULL, NULL, NULL, "long-domain.example.net b.ex");
	resolvconf_part_add(&part, &more);
	CHECK(strcmp(part.search + 240, " b.ex") == 0);
}
