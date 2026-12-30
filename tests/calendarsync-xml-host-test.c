/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the reader of a WebDAV answer's XML (calendarsync/xml.c):
 * names by their name space, texts, what is refused, the limits, and damaged
 * documents.
 */

#include "userland/desktop/calendarsync/xml.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The name spaces of WebDAV and CalDAV. */
#define DAV	"DAV:"
#define CALDAV	"urn:ietf:params:xml:ns:caldav"

/* A multistatus of a calendar query (RFC 4791). */
static const char RFC_QUERY[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\" ?>\n"
	"<D:multistatus xmlns:D=\"DAV:\"\n"
	"           xmlns:C=\"urn:ietf:params:xml:ns:caldav\">\n"
	"  <D:response>\n"
	"    <D:href>http://cal.example.com/bernard/work/abcd2.ics</D:href>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <D:getetag>\"fffff-abcd2\"</D:getetag>\n"
	"        <C:calendar-data>BEGIN:VCALENDAR\n"
	"VERSION:2.0\n"
	"BEGIN:VEVENT\n"
	"SUMMARY:Event #2 bis bis\n"
	"UID:00959BC664CA650E933C892C@example.com\n"
	"END:VEVENT\n"
	"END:VCALENDAR\n"
	"</C:calendar-data>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 200 OK</D:status>\n"
	"    </D:propstat>\n"
	"  </D:response>\n"
	"  <D:response>\n"
	"    <D:href>http://cal.example.com/bernard/work/abcd3.ics</D:href>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <D:getetag>\"fffff-abcd3\"</D:getetag>\n"
	"        <C:calendar-data>BEGIN:VCALENDAR\n"
	"END:VCALENDAR\n"
	"</C:calendar-data>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 200 OK</D:status>\n"
	"    </D:propstat>\n"
	"  </D:response>\n"
	"</D:multistatus>\n";

/* A multistatus of a calendar multiget (RFC 4791). */
static const char RFC_MULTIGET[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\" ?>\n"
	"<D:multistatus xmlns:D=\"DAV:\"\n"
	"               xmlns:C=\"urn:ietf:params:xml:ns:caldav\">\n"
	"  <D:response>\n"
	"    <D:href>http://cal.example.com/bernard/work/abcd3.ics</D:href>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <D:getetag>\"fffff-abcd3\"</D:getetag>\n"
	"        <C:calendar-data>BEGIN:VCALENDAR\r\n"
	"ORGANIZER:mailto:cyrus@example.com\r\n"
	"END:VCALENDAR\r\n"
	"</C:calendar-data>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 200 OK</D:status>\n"
	"    </D:propstat>\n"
	"  </D:response>\n"
	"</D:multistatus>\n";

/* The first synchronization of a collection (RFC 6578). */
static const char RFC_INITIAL[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\" ?>\n"
	"<D:multistatus xmlns:D=\"DAV:\">\n"
	"  <D:response>\n"
	"    <D:href\n"
	">http://webdav.example.com/home/cyrusdaboo/test.doc</D:href>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <D:getetag>\"00001-abcd1\"</D:getetag>\n"
	"        <R:bigbox xmlns:R=\"urn:ns.example.com:boxschema\">\n"
	"          <R:BoxType>Box type A</R:BoxType>\n"
	"        </R:bigbox>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 200 OK</D:status>\n"
	"    </D:propstat>\n"
	"  </D:response>\n"
	"  <D:response>\n"
	"    <D:href\n"
	">http://webdav.example.com/home/cyrusdaboo/vcard.vcf</D:href>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <D:getetag>\"00002-abcd1\"</D:getetag>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 200 OK</D:status>\n"
	"    </D:propstat>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <R:bigbox xmlns:R=\"urn:ns.example.com:boxschema\"/>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 404 Not Found</D:status>\n"
	"    </D:propstat>\n"
	"  </D:response>\n"
	"  <D:response>\n"
	"    <D:href\n"
	">http://webdav.example.com/home/cyrusdaboo/calendar.ics</D:href>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <D:getetag>\"00003-abcd1\"</D:getetag>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 200 OK</D:status>\n"
	"    </D:propstat>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <R:bigbox xmlns:R=\"urn:ns.example.com:boxschema\"/>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 404 Not Found</D:status>\n"
	"    </D:propstat>\n"
	"  </D:response>\n"
	"  <D:sync-token>http://example.com/ns/sync/1234</D:sync-token>\n"
	"</D:multistatus>\n";

/* The changes of a collection since a token (RFC 6578). */
static const char RFC_CHANGES[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\" ?>\n"
	"<D:multistatus xmlns:D=\"DAV:\">\n"
	"  <D:response>\n"
	"    <D:href\n"
	">http://webdav.example.com/home/cyrusdaboo/file.xml</D:href>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <D:getetag>\"00004-abcd1\"</D:getetag>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 200 OK</D:status>\n"
	"    </D:propstat>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <R:bigbox xmlns:R=\"urn:ns.example.com:boxschema\"/>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 404 Not Found</D:status>\n"
	"    </D:propstat>\n"
	"  </D:response>\n"
	"  <D:response>\n"
	"    <D:href\n"
	">http://webdav.example.com/home/cyrusdaboo/vcard.vcf</D:href>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <D:getetag>\"00002-abcd2\"</D:getetag>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 200 OK</D:status>\n"
	"    </D:propstat>\n"
	"    <D:propstat>\n"
	"      <D:prop>\n"
	"        <R:bigbox xmlns:R=\"urn:ns.example.com:boxschema\"/>\n"
	"      </D:prop>\n"
	"      <D:status>HTTP/1.1 404 Not Found</D:status>\n"
	"    </D:propstat>\n"
	"  </D:response>\n"
	"  <D:response>\n"
	"    <D:href\n"
	">http://webdav.example.com/home/cyrusdaboo/test.doc</D:href>\n"
	"    <D:status>HTTP/1.1 404 Not Found</D:status>\n"
	"  </D:response>\n"
	"  <D:sync-token>http://example.com/ns/sync/1238</D:sync-token>\n"
	"</D:multistatus>\n";

/* The number of checks that failed. */
static int failures;

static void check(int good, const char *what, int line);
static struct cs_xml *read_text(const char *text);
static size_t child(const struct cs_xml *xml, size_t parent, const char *space, const char *name);
static void test_first(void);
static void test_multistatus(void);
static void expect(const char *document, const char *const *wanted, size_t count, const char *token, const char *data);
static void summarize(const struct cs_xml *xml, size_t response, char *line, size_t room);
static void test_names(void);

/*
 * Runs the tests and tells the result.
 */
int
main(void)
{
	/* X1: the same answer under three spellings of the names. */
	test_first();

	/* X2: the multistatus examples of CalDAV and collection synchronization. */
	test_multistatus();

	/* X3: name spaces and attributes. */
	test_names();

	/* The last line tells the result. */
	if (failures != 0) {
		printf("calendarsync-xml: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-xml: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check and tells the line of a failed one. */
static void
check(
	int good,
	const char *what,
	int line)
{
	/* A check that holds says nothing. */
	if (good)
		return;

	failures++;
	printf("line %d: %s\n", line, what);
}

/* Reads a document that must be good. */
static struct cs_xml *
read_text(
	const char *text)
{
	struct cs_xml *xml;
	int error;

	/* Reads it whole. */
	xml = NULL;
	error = cs_xml_read(text, strlen(text), &xml);
	check(error == 0, "a good document is read", __LINE__);

	/* Succeeded: NULL when it was refused. */
	return xml;
}

/* The first child of that name. */
static size_t
child(
	const struct cs_xml *xml,
	size_t parent,
	const char *space,
	const char *name)
{
	size_t found;

	/* Asks for the first one. */
	found = cs_xml_next(xml, parent, space, name, 0);

	/* Succeeded: 0 when there is none. */
	return found;
}

/* X1: an href and a calendar-data under D:, x: and the default prefix. */
static void
test_first(void)
{
	static const char *const documents[3] = {
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<D:multistatus xmlns:D=\"DAV:\" xmlns=\"urn:ietf:params:xml:ns:caldav\"><D:response><D:href>/1/a%20b.ics</D:href>\n"
		"<calendar-data><![CDATA[BEGIN:VCALENDAR]]>&#10;END</calendar-data></D:response></D:multistatus>",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<x:multistatus xmlns:x=\"DAV:\" xmlns=\"urn:ietf:params:xml:ns:caldav\"><x:response><x:href>/1/a%20b.ics</x:href>\n"
		"<calendar-data><![CDATA[BEGIN:VCALENDAR]]>&#10;END</calendar-data></x:response></x:multistatus>",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		"<multistatus xmlns=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><response><href>/1/a%20b.ics</href>\n"
		"<C:calendar-data><![CDATA[BEGIN:VCALENDAR]]>&#10;END</C:calendar-data></response></multistatus>"
	};
	struct cs_xml *xml;
	const char *space;
	const char *name;
	size_t multistatus;
	size_t response;
	size_t href;
	size_t data;
	int i;

	/* Each spelling gives the same answer. */
	for (i = 0; i < 3; i++) {
		xml = read_text(documents[i]);
		if (xml == NULL)
			continue;

		multistatus = child(xml, 0, DAV, "multistatus");
		response = child(xml, multistatus, DAV, "response");
		href = child(xml, response, DAV, "href");
		data = child(xml, response, CALDAV, "calendar-data");
		check(multistatus != 0 && response != 0 && href != 0 && data != 0, "the elements are found", __LINE__);
		check(strcmp(cs_xml_text(xml, href), "/1/a%20b.ics") == 0, "the href keeps its escapes", __LINE__);
		check(strcmp(cs_xml_text(xml, data), "BEGIN:VCALENDAR\nEND") == 0, "CDATA and a reference are text", __LINE__);
		space = NULL;
		name = cs_xml_name(xml, data, &space);
		check(strcmp(name, "calendar-data") == 0 && strcmp(space, CALDAV) == 0, "the name and its space", __LINE__);

		/* There is no second one, and none of another space. */
		check(cs_xml_next(xml, multistatus, DAV, "response", response) == 0, "one response", __LINE__);
		check(child(xml, response, CALDAV, "href") == 0, "a name of another space is not found", __LINE__);
		cs_xml_free(xml);
	}
}

/* One line of a response: its href, then the number of each status inside it. */
static void
summarize(
	const struct cs_xml *xml,
	size_t response,
	char *line,
	size_t room)
{
	size_t propstat;
	size_t status;
	size_t href;
	size_t used;

	/* The href first. */
	href = child(xml, response, DAV, "href");
	snprintf(line, room, "%s", cs_xml_text(xml, href));

	/* The status of the response itself, then of each propstat. */
	status = child(xml, response, DAV, "status");
	if (status != 0) {
		used = strlen(line);
		snprintf(line + used, room - used, " %.3s", cs_xml_text(xml, status) + 9);
	}
	for (propstat = child(xml, response, DAV, "propstat");
	     propstat != 0;
	     propstat = cs_xml_next(xml, response, DAV, "propstat", propstat)) {
		status = child(xml, propstat, DAV, "status");
		used = strlen(line);
		snprintf(line + used, room - used, " %.3s", cs_xml_text(xml, status) + 9);
	}
}

/* Checks the responses, the sync token and one calendar-data of a multistatus. */
static void
expect(
	const char *document,
	const char *const *wanted,
	size_t count,
	const char *token,
	const char *data)
{
	struct cs_xml *xml;
	size_t multistatus;
	size_t response;
	size_t node;
	size_t found;
	char line[256];

	/* Reads the document. */
	xml = read_text(document);
	if (xml == NULL)
		return;
	multistatus = child(xml, 0, DAV, "multistatus");
	check(multistatus != 0, "a multistatus", __LINE__);

	/* Each response in order. */
	found = 0;
	for (response = child(xml, multistatus, DAV, "response");
	     response != 0;
	     response = cs_xml_next(xml, multistatus, DAV, "response", response)) {
		summarize(xml, response, line, sizeof(line));
		if (found < count) {
			if (strcmp(line, wanted[found]) != 0)
				printf("got \"%s\"\n", line);
			check(strcmp(line, wanted[found]) == 0, "the response", __LINE__);
		}
		found++;
	}
	check(found == count, "the number of responses", __LINE__);

	/* The sync token, when the answer has one. */
	node = child(xml, multistatus, DAV, "sync-token");
	if (token == NULL) {
		check(node == 0, "no sync token", __LINE__);
	} else {
		check(node != 0 && strcmp(cs_xml_text(xml, node), token) == 0, "the sync token", __LINE__);
	}

	/* The last line of the calendar data of the first response. */
	if (data != NULL) {
		response = child(xml, multistatus, DAV, "response");
		node = child(xml, response, DAV, "propstat");
		node = child(xml, node, DAV, "prop");
		node = child(xml, node, CALDAV, "calendar-data");
		check(node != 0 && strstr(cs_xml_text(xml, node), data) != NULL, "the calendar data", __LINE__);
	}
	cs_xml_free(xml);
}

/* X2: after the examples of RFC 4791 and RFC 6578. */
static void
test_multistatus(void)
{
	static const char *const two[] = {
		"http://cal.example.com/bernard/work/abcd2.ics 200",
		"http://cal.example.com/bernard/work/abcd3.ics 200"
	};
	static const char *const one[] = {
		"http://cal.example.com/bernard/work/abcd3.ics 200"
	};
	static const char *const initial[] = {
		"http://webdav.example.com/home/cyrusdaboo/test.doc 200",
		"http://webdav.example.com/home/cyrusdaboo/vcard.vcf 200 404",
		"http://webdav.example.com/home/cyrusdaboo/calendar.ics 200 404"
	};
	static const char *const changes[] = {
		"http://webdav.example.com/home/cyrusdaboo/file.xml 200 404",
		"http://webdav.example.com/home/cyrusdaboo/vcard.vcf 200 404",
		"http://webdav.example.com/home/cyrusdaboo/test.doc 404"
	};

	expect(RFC_QUERY, two, 2, NULL, "SUMMARY:Event #2 bis bis\n");
	expect(RFC_MULTIGET, one, 1, NULL, "ORGANIZER:mailto:cyrus@example.com\n");
	expect(RFC_INITIAL, initial, 3, "http://example.com/ns/sync/1234", NULL);
	expect(RFC_CHANGES, changes, 3, "http://example.com/ns/sync/1238", NULL);
}

/* X3: declarations that nest, are removed or are missing, and attributes. */
static void
test_names(void)
{
	struct cs_xml *xml;
	const char *space;
	size_t root;
	size_t first;
	size_t second;
	size_t node;
	int error;

	/* An inner declaration wins and ends with its element. */
	xml = read_text("<p:a xmlns:p=\"one\"><p:b xmlns:p=\"two\"><p:c/></p:b><p:d/></p:a>");
	if (xml != NULL) {
		root = child(xml, 0, "one", "a");
		first = child(xml, root, "two", "b");
		check(root != 0 && first != 0 && child(xml, first, "two", "c") != 0, "the inner prefix", __LINE__);
		check(child(xml, root, "one", "d") != 0, "the outer prefix again", __LINE__);
		cs_xml_free(xml);
	}

	/* An element uses its own declaration, and xmlns="" takes the default away. */
	xml = read_text("<a xmlns=\"one\"><p:b xmlns:p=\"two\" /><c xmlns=\"\"><d/></c><e/></a>");
	if (xml != NULL) {
		root = child(xml, 0, "one", "a");
		check(root != 0 && child(xml, root, "two", "b") != 0, "its own prefix", __LINE__);
		first = child(xml, root, "", "c");
		check(first != 0 && child(xml, first, "", "d") != 0, "no default name space", __LINE__);
		check(child(xml, root, "one", "e") != 0, "the default again", __LINE__);
		space = "?";
		check(strcmp(cs_xml_name(xml, first, &space), "c") == 0 && space[0] == '\0', "no space is empty", __LINE__);
		cs_xml_free(xml);
	}

	/* "xml:" needs no declaration; an attribute without a prefix has no space. */
	xml = read_text("<a xmlns=\"one\" xmlns:q=\"two\" z=\"last\" q:z=\"other\" a='first' xml:lang=\"en\">"
			"<b z=\"  x\ty\r\nz&#10;w \"/></a>");
	if (xml != NULL) {
		root = child(xml, 0, "one", "a");
		check(cs_xml_attribute(xml, root, "z") != NULL && strcmp(cs_xml_attribute(xml, root, "z"), "last") == 0, "z", __LINE__);
		check(cs_xml_attribute(xml, root, "a") != NULL && strcmp(cs_xml_attribute(xml, root, "a"), "first") == 0, "a", __LINE__);
		check(cs_xml_attribute(xml, root, "lang") == NULL, "a prefixed attribute is not of no space", __LINE__);
		check(cs_xml_attribute(xml, root, "xmlns") == NULL, "a declaration is no attribute", __LINE__);
		check(cs_xml_attribute(xml, root, "none") == NULL, "no such attribute", __LINE__);
		node = child(xml, root, NULL, NULL);
		check(cs_xml_attribute(xml, node, "z") != NULL && strcmp(cs_xml_attribute(xml, node, "z"), "  x y z\nw ") == 0, "literal ends are spaces", __LINE__);
		cs_xml_free(xml);
	}

	/* Children are walked in order, and numbers of another parent are refused. */
	xml = read_text("<a><b/><c/><b/></a>");
	if (xml != NULL) {
		root = child(xml, 0, "", "a");
		first = child(xml, root, "", "b");
		second = cs_xml_next(xml, root, "", "b", first);
		check(first != 0 && second > first, "the second b", __LINE__);
		check(cs_xml_next(xml, root, NULL, NULL, first) == child(xml, root, "", "c"), "any name", __LINE__);
		check(cs_xml_next(xml, root, "", "b", second) == 0, "no more", __LINE__);
		check(cs_xml_next(xml, first, NULL, NULL, second) == 0, "not a child of that one", __LINE__);
		check(cs_xml_next(xml, 1000, NULL, NULL, 0) == 0, "no such element", __LINE__);
		check(cs_xml_text(xml, 1000)[0] == '\0', "no such text", __LINE__);
		cs_xml_free(xml);
	}

	/* A prefix nothing declares is refused. */
	xml = NULL;
	error = cs_xml_read("<p:a/>", 6, &xml);
	check(error == EINVAL && xml == NULL, "an unknown prefix", __LINE__);
}
