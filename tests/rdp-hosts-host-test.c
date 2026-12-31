/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the RDP host list's text form and target strings: a full list
 * of long fields is written whole and reads back the same, values the parser
 * would change are quoted, control characters are refused, IPv6 addresses
 * are kept without brackets, and typed targets are split as written.
 */

#include "apps/terminal/common/rdp-hosts.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The list written and the one read back, static for their size. */
static struct rdp_host_list written;
static struct rdp_host_list read_back;

static int round_trip(size_t first_length);
static int unended(void);
static int targets(void);
static int target_is(const char *spec, const char *domain, const char *user, const char *host, uint16_t port);
static int target_refused(const char *spec);
static int long_hosts(void);
static int quoted_values(void);
static int control_characters(void);
static int hosts_text(void);
static int dropped_hosts(void);
static int address_texts(void);
static int same_entry(const struct rdp_host_entry *a, const struct rdp_host_entry *b);
static void fill(char *field, size_t size, char letter);

/*
 * Writes long lists of many total sizes, and one that is refused.
 */
int
main(
	void)
{
	size_t length;
	char *text;
	size_t size;
	int failed;
	int error;

	/* Each length of the first host name shifts where the later blocks start. */
	for (length = 1U; length < sizeof(written.entries[0].host_name); length++) {
		failed = round_trip(length);
		if (failed != 0)
			return 1;
	}

	/* Fields without an end are cut at their size: the text is that of the longest list. */
	failed = unended();
	if (failed != 0)
		return 1;

	/* Targets as typed. */
	failed = targets();
	if (failed != 0)
		return 1;

	/* Hosts and users at their longest. */
	failed = long_hosts();
	if (failed != 0)
		return 1;

	/* Values that need quoting. */
	failed = quoted_values();
	if (failed != 0)
		return 1;

	/* Values that are refused. */
	failed = control_characters();
	if (failed != 0)
		return 1;

	/* A list written by hand. */
	failed = hosts_text();
	if (failed != 0)
		return 1;

	/* A list too long. */
	failed = dropped_hosts();
	if (failed != 0)
		return 1;

	/* Addresses as shown. */
	failed = address_texts();
	if (failed != 0)
		return 1;

	/* A list that claims more entries than it holds is refused. */
	memset(&written, 0, sizeof(written));
	written.count = RDP_HOSTS_MAX + 1U;
	error = rdp_hosts_format(&written, &text, &size);
	if (error != EINVAL) {
		fprintf(stderr, "rdp-hosts: an impossible count was taken\n");
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("rdp-hosts: PASS\n");
	return 0;
}

/* Writes a full list whose first host name has the length, and reads it back. */
static int
round_trip(
	size_t first_length)
{
	struct rdp_host_entry *entry;
	char *text;
	size_t size;
	size_t length;
	unsigned i;
	int error;
	int wrong;
	int same;

	/* Fills every entry with its longest values. */
	memset(&written, 0, sizeof(written));
	written.count = RDP_HOSTS_MAX;
	for (i = 0U; i < RDP_HOSTS_MAX; i++) {
		entry = &written.entries[i];
		fill(entry->name, sizeof(entry->name), (char)('a' + (int)(i % 26U)));
		fill(entry->host_name, sizeof(entry->host_name), 'h');
		fill(entry->user, sizeof(entry->user), 'u');
		fill(entry->domain, sizeof(entry->domain), 'd');
		entry->port = 65535U;
		entry->width = 7680U;
		entry->height = 4320U;
	}

	/* A first host name of the length asked for. */
	memset(written.entries[0].host_name + first_length, 0,
	       sizeof(written.entries[0].host_name) - first_length);

	/* Writes the list; the size is that of the text. */
	text = NULL;
	size = 0U;
	wrong = 1;
	error = rdp_hosts_format(&written, &text, &size);
	if (error == 0) {
		length = strlen(text);
		if (length == size)
			wrong = 0;
	}

	/* A list not written whole fails at once. */
	if (wrong != 0) {
		fprintf(stderr, "rdp-hosts: the list was not written whole\n");
		return 1;
	}

	/* The text reads back as the same list. */
	error = rdp_hosts_parse(text, size, 3389U, &read_back);
	if (error != 0 || read_back.count != written.count) {
		fprintf(stderr, "rdp-hosts: the list was not read back whole\n");
		return 1;
	}

	/* Every entry reads back as written. */
	for (i = 0U; i < RDP_HOSTS_MAX; i++) {
		same = same_entry(&written.entries[i], &read_back.entries[i]);
		if (!same) {
			fprintf(stderr, "rdp-hosts: entry %u read back differs\n", i);
			return 1;
		}
	}

	/* The text goes. */
	free(text);

	/* Succeeded: the list survived the trip. */
	return 0;
}

/* Writes a list whose fields have no terminating NUL, and reads it back. */
static int
unended(
	void)
{
	struct rdp_host_entry *entry;
	char *text;
	size_t size;
	size_t name_length;
	size_t host_length;
	size_t user_length;
	size_t domain_length;
	unsigned i;
	int error;

	/* Every byte of every field is a letter. */
	for (i = 0U; i < RDP_HOSTS_MAX; i++) {
		entry = &written.entries[i];
		memset(entry->name, 'n', sizeof(entry->name));
		memset(entry->host_name, 'h', sizeof(entry->host_name));
		memset(entry->user, 'u', sizeof(entry->user));
		memset(entry->domain, 'd', sizeof(entry->domain));
	}

	/* The text ends each field one byte before its size. */
	text = NULL;
	size = 0U;
	error = rdp_hosts_format(&written, &text, &size);
	if (error == 0)
		error = rdp_hosts_parse(text, size, 3389U, &read_back);

	/* The whole list comes back. */
	if (error != 0 || read_back.count != RDP_HOSTS_MAX) {
		fprintf(stderr, "rdp-hosts: a list without ends was not written\n");
		return 1;
	}

	/* The text goes; the fields are looked at below. */
	free(text);
	for (i = 0U; i < RDP_HOSTS_MAX; i++) {
		entry = &read_back.entries[i];
		name_length = strlen(entry->name);
		host_length = strlen(entry->host_name);
		user_length = strlen(entry->user);
		domain_length = strlen(entry->domain);
		if (name_length != sizeof(entry->name) - 1U ||
		    host_length != sizeof(entry->host_name) - 1U ||
		    user_length != sizeof(entry->user) - 1U ||
		    domain_length != sizeof(entry->domain) - 1U) {
			fprintf(stderr, "rdp-hosts: a field without an end was not cut\n");
			return 1;
		}
	}

	/* Succeeded: every field was cut at its size. */
	return 0;
}

/* Splits typed targets into domain, user, host and port. */
static int
targets(
	void)
{
	int failed;

	/* Addresses with and without brackets, and names with one colon. */
	failed = 0;
	failed += target_is("::1", "", "", "::1", 3389U);
	failed += target_is("fe80::1%2", "", "", "fe80::1%2", 3389U);
	failed += target_is("[::1]", "", "", "::1", 3389U);
	failed += target_is("[::1]:3390", "", "", "::1", 3390U);
	failed += target_is("alice@[fe80::1%2]:3391", "", "alice", "fe80::1%2", 3391U);
	failed += target_is("h:3390", "", "", "h", 3390U);
	failed += target_is("  rdp://h", "", "", "h", 3389U);

	/* The user ends at the last '@', and the domain at the first '\' before it. */
	failed += target_is("user@corp.example@host", "", "user@corp.example", "host", 3389U);
	failed += target_is("CORP\\bob@h", "CORP", "bob", "h", 3389U);
	failed += target_is("CORP\\bob@corp.example@h:13389", "CORP", "bob@corp.example", "h", 13389U);

	/* Brackets that do not close, or close before something else, and control characters. */
	failed += target_refused("[::1");
	failed += target_refused("[::1]x");
	failed += target_refused("[::1]:");
	failed += target_refused("[]");
	failed += target_refused("h]");
	failed += target_refused("h[1]");
	failed += target_refused("h:");
	failed += target_refused("h:0");
	failed += target_refused("h:65536");
	failed += target_refused("h:4294967298");
	failed += target_refused("alice@");
	failed += target_refused("h\n");
	failed += target_refused("al\x7fice@h");
	if (failed != 0)
		return 1;

	/* Succeeded: every target was split or refused as expected. */
	return 0;
}

/* Returns 0 when the target splits into the parts, 1 after saying which. */
static int
target_is(
	const char *spec,
	const char *domain,
	const char *user,
	const char *host,
	uint16_t port)
{
	struct rdp_host_entry entry;
	int error;
	int domain_differs;
	int user_differs;
	int host_differs;

	/* Parses the target; the parts of a refused one are not compared. */
	error = rdp_hosts_parse_target(spec, 3389U, &entry);
	domain_differs = 0;
	user_differs = 0;
	host_differs = 0;
	if (error == 0) {
		domain_differs = strcmp(entry.domain, domain);
		user_differs = strcmp(entry.user, user);
		host_differs = strcmp(entry.host_name, host);
	}

	/* Every part must be as written. */
	if (error != 0 || domain_differs != 0 || user_differs != 0 || host_differs != 0 || entry.port != port) {
		fprintf(stderr, "rdp-hosts: target '%s' split wrong (error %d, '%s' '%s' '%s' %u)\n",
			spec, error, entry.domain, entry.user, entry.host_name, (unsigned)entry.port);
		return 1;
	}

	/* Succeeded: the parts are the expected ones. */
	return 0;
}

/* Returns 0 when the target is refused with EINVAL, 1 after saying which. */
static int
target_refused(
	const char *spec)
{
	struct rdp_host_entry entry;
	int error;

	/* Parses the target, which must not be taken. */
	error = rdp_hosts_parse_target(spec, 3389U, &entry);
	if (error != EINVAL) {
		fprintf(stderr, "rdp-hosts: target '%s' was not refused (%d)\n", spec, error);
		return 1;
	}

	/* Succeeded: the target was refused. */
	return 0;
}

/* A host of 255 bytes is taken whole, and a longer part of a target is refused. */
static int
long_hosts(
	void)
{
	struct rdp_host_entry entry;
	char spec[600];
	size_t length;
	int error;
	int failed;

	/* 255 bytes fit the host field. */
	memset(spec, 'h', 255U);
	spec[255] = '\0';
	error = rdp_hosts_parse_target(spec, 3389U, &entry);
	length = 0U;
	if (error == 0)
		length = strlen(entry.host_name);

	/* The whole of it is taken. */
	if (error != 0 || length != 255U) {
		fprintf(stderr, "rdp-hosts: a host of 255 bytes was not taken (%d)\n", error);
		return 1;
	}

	/* 256 bytes do not, and nor does a user of 128. */
	memset(spec, 'h', 256U);
	spec[256] = '\0';
	failed = target_refused(spec);
	if (failed != 0)
		return 1;

	/* The user of 128. */
	memset(spec, 'u', 128U);
	memcpy(spec + 128, "@h", 3U);
	failed = target_refused(spec);
	if (failed != 0)
		return 1;

	/* Succeeded: no part was cut into another. */
	return 0;
}

/* Values the parser would change are quoted, and read back as written. */
static int
quoted_values(
	void)
{
	static const char *const values[] = {
		"\"x\"", " x ", "=x", "x ", "\"", "plain value", "=\"a b\" "
	};
	struct rdp_host_entry *entry;
	char *text;
	size_t size;
	size_t i;
	int error;
	int parse_error;
	int same;

	/* Puts each value in every text field of its own entry. */
	memset(&written, 0, sizeof(written));
	for (i = 0U; i < sizeof(values) / sizeof(values[0]); i++) {
		entry = &written.entries[written.count++];
		snprintf(entry->name, sizeof(entry->name), "%s", values[i]);
		snprintf(entry->host_name, sizeof(entry->host_name), "%s", values[i]);
		snprintf(entry->user, sizeof(entry->user), "%s", values[i]);
		snprintf(entry->domain, sizeof(entry->domain), "%s", values[i]);
		entry->port = 3389U;
	}

	/* An IPv6 address and another port make the trip too. */
	entry = &written.entries[written.count++];
	snprintf(entry->name, sizeof(entry->name), "six");
	snprintf(entry->host_name, sizeof(entry->host_name), "::1");
	entry->port = 3390U;

	/* Writes and reads back the list. */
	text = NULL;
	size = 0U;
	error = rdp_hosts_format(&written, &text, &size);
	parse_error = 0;
	if (error == 0)
		parse_error = rdp_hosts_parse(text, size, 3389U, &read_back);

	/* Every entry comes back. */
	if (error != 0 || parse_error != 0 || read_back.count != written.count) {
		fprintf(stderr, "rdp-hosts: the quoted list was not read back (%d)\n", error);
		return 1;
	}

	/* Every value reads back as written. */
	for (i = 0U; i < written.count; i++) {
		same = same_entry(&written.entries[i], &read_back.entries[i]);
		if (!same) {
			fprintf(stderr, "rdp-hosts: quoted entry %u read back differs\n", (unsigned)i);
			return 1;
		}
	}

	/* The text goes. */
	free(text);

	/* Succeeded: every value came back as it was. */
	return 0;
}

/* A control character in any field stops the writing before anything is made. */
static int
control_characters(
	void)
{
	static const char bad[] = { '\n', '\r', '\t', 0x1f, 0x7f, 0x01 };
	static char untouched[1];
	char *fields[4];
	char *text;
	size_t size;
	size_t field;
	size_t i;
	int error;
	int valid[4];

	/* Every field, with every kind of control character, in the second entry. */
	for (field = 0U; field < 4U; field++) {
		for (i = 0U; i < sizeof(bad); i++) {
			memset(&written, 0, sizeof(written));
			written.count = 2U;
			snprintf(written.entries[0].name, sizeof(written.entries[0].name), "ok");
			fields[0] = written.entries[1].name;
			fields[1] = written.entries[1].host_name;
			fields[2] = written.entries[1].user;
			fields[3] = written.entries[1].domain;
			fields[field][0] = 'a';
			fields[field][1] = bad[i];
			fields[field][2] = 'b';

			/* A refusal leaves both outputs alone. */
			text = untouched;
			size = 99U;
			error = rdp_hosts_format(&written, &text, &size);
			if (error != EINVAL || text != untouched || size != 99U) {
				fprintf(stderr, "rdp-hosts: field %u with byte %d was written\n",
					(unsigned)field, (int)bad[i]);
				return 1;
			}
		}
	}

	/* The text check itself. */
	valid[0] = rdp_hosts_text_valid("caf\xc3\xa9 :[]\"=");
	valid[1] = rdp_hosts_text_valid("a\nb");
	valid[2] = rdp_hosts_text_valid("a\x7f");
	valid[3] = rdp_hosts_text_valid(NULL);
	if (valid[0] != 1 || valid[1] != 0 || valid[2] != 0 || valid[3] != 0) {
		fprintf(stderr, "rdp-hosts: the text check is wrong\n");
		return 1;
	}

	/* Succeeded: nothing with a control character is written. */
	return 0;
}

/* Brackets and large ports in a hand-written rdp/hosts. */
static int
hosts_text(
	void)
{
	static const char text[] =
		"Host [::1]\n"
		"Host six\n"
		"    HostName [fe80::1%2]\n"
		"Host big\n"
		"    Port 4294967296\n"
		"Host bigger\n"
		"    Port 4294967298\n"
		"Host biggest\n"
		"    Port 4294967299\n"
		"Host wide\n"
		"    Width 4294967936\n"
		"    Height 1080\n";
	int error;
	int name_differs;
	int address_differs;
	int bracketed_differs;

	/* Reads the list. */
	error = rdp_hosts_parse(text, sizeof(text) - 1U, 3389U, &read_back);
	if (error != 0 || read_back.count != 6U || read_back.dropped != 0U) {
		fprintf(stderr, "rdp-hosts: the hand-written list was not read\n");
		return 1;
	}

	/* The brackets come off the address, not off the name. */
	name_differs = strcmp(read_back.entries[0].name, "[::1]");
	address_differs = strcmp(read_back.entries[0].host_name, "::1");
	bracketed_differs = strcmp(read_back.entries[1].host_name, "fe80::1%2");
	if (name_differs != 0 || address_differs != 0 || bracketed_differs != 0) {
		fprintf(stderr, "rdp-hosts: brackets were not taken off the address\n");
		return 1;
	}

	/* A number over 32 bits keeps the default. */
	if (read_back.entries[2].port != 3389U || read_back.entries[3].port != 3389U ||
	    read_back.entries[4].port != 3389U || read_back.entries[5].width != 0U) {
		fprintf(stderr, "rdp-hosts: a number over 32 bits was taken\n");
		return 1;
	}

	/* Succeeded: the list was read as meant. */
	return 0;
}

/* A list of more blocks than fit says how many it left out. */
static int
dropped_hosts(
	void)
{
	static char text[4096];
	size_t length;
	unsigned i;
	int error;
	int differs;

	/* 33 blocks, one more than fit. */
	length = 0U;
	for (i = 0U; i < RDP_HOSTS_MAX + 1U; i++)
		length += (size_t)snprintf(text + length, sizeof(text) - length, "Host h%u\n    User u\n", i);

	/* Only the blocks that fit are kept. */
	error = rdp_hosts_parse(text, length, 3389U, &read_back);
	differs = strcmp(read_back.entries[RDP_HOSTS_MAX - 1U].name, "h31");
	if (error != 0 || read_back.count != RDP_HOSTS_MAX || read_back.dropped != 1U || differs != 0) {
		fprintf(stderr, "rdp-hosts: the dropped block was not counted\n");
		return 1;
	}

	/* Succeeded: the count says one was left out. */
	return 0;
}

/* A host and port shown together. */
static int
address_texts(
	void)
{
	char out[RDP_HOSTS_ADDRESS_MAX];
	char host[256];
	char tiny[6];
	size_t length;
	int error;
	int other_error;
	int differs;

	/* A name. */
	error = rdp_hosts_address_text("h", 3389U, out, sizeof(out));
	differs = 1;
	if (error == 0)
		differs = strcmp(out, "h:3389");

	/* Its text is name and port. */
	if (differs != 0) {
		fprintf(stderr, "rdp-hosts: an address was written wrong: %s\n", out);
		return 1;
	}

	/* An address with colons. */
	error = rdp_hosts_address_text("::1", 3390U, out, sizeof(out));
	differs = 1;
	if (error == 0)
		differs = strcmp(out, "[::1]:3390");

	/* Its text has brackets. */
	if (differs != 0) {
		fprintf(stderr, "rdp-hosts: an address was written wrong: %s\n", out);
		return 1;
	}

	/* The longest host. */
	memset(host, ':', sizeof(host) - 1U);
	host[sizeof(host) - 1U] = '\0';
	error = rdp_hosts_address_text(host, 65535U, out, sizeof(out));
	length = 0U;
	if (error == 0)
		length = strlen(out);

	/* It fits the address buffer. */
	if (error != 0 || length != 263U) {
		fprintf(stderr, "rdp-hosts: the longest host does not fit\n");
		return 1;
	}

	/* No room: nothing is shown cut. */
	error = rdp_hosts_address_text("h", 3389U, tiny, sizeof(tiny));
	other_error = rdp_hosts_address_text(NULL, 1U, out, sizeof(out));
	if (error != ERANGE || tiny[0] != '\0' || other_error != EINVAL) {
		fprintf(stderr, "rdp-hosts: a short buffer was not refused\n");
		return 1;
	}

	/* Succeeded: every address was written as expected. */
	return 0;
}

/* Returns whether two entries hold the same settings. */
static int
same_entry(
	const struct rdp_host_entry *a,
	const struct rdp_host_entry *b)
{
	int differs;

	/* The texts first. */
	differs = strcmp(a->name, b->name);
	if (differs != 0)
		return 0;

	/* The host name. */
	differs = strcmp(a->host_name, b->host_name);
	if (differs != 0)
		return 0;

	/* The user. */
	differs = strcmp(a->user, b->user);
	if (differs != 0)
		return 0;

	/* The domain. */
	differs = strcmp(a->domain, b->domain);
	if (differs != 0)
		return 0;

	/* Then the numbers. */
	if (a->port != b->port || a->width != b->width || a->height != b->height)
		return 0;

	/* Succeeded: the settings are the same. */
	return 1;
}

/* Fills a string field to its full size with one letter. */
static void
fill(
	char *field,
	size_t size,
	char letter)
{
	memset(field, letter, size - 1U);
	field[size - 1U] = '\0';
}
