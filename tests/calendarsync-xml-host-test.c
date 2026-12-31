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
#include <time.h>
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
static void test_texts(void);
static void round_trip(const char *text);
static void test_refused(void);
static void refused(const char *document, size_t length, int wanted, int line);
static void test_limits(void);
static void limit(char *document, size_t length, int wanted, int line);
static char *nested(size_t depth, size_t *length);
static char *flat(size_t count, size_t *length);
static char *crowded(size_t count, size_t *length);
static void test_damaged(void);
static void damaged(const char *text, size_t length);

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

	/* X4: texts, and texts written back. */
	test_texts();

	/* X5: what is refused. */
	test_refused();

	/* X6: the limits and damaged documents. */
	test_limits();
	test_damaged();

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

/* A text written into an element and an attribute reads back the same. */
static void
round_trip(
	const char *text)
{
	struct cs_xml *xml;
	char *escaped;
	char *document;
	size_t room;
	size_t root;
	int error;

	/* Writes it twice into one element. */
	escaped = NULL;
	error = cs_xml_escape(text, &escaped);
	check(error == 0 && escaped != NULL, "a text is escaped", __LINE__);
	if (escaped == NULL)
		return;
	room = strlen(escaped) * 2 + 32;
	document = malloc(room);
	snprintf(document, room, "<a v=\"%s\">%s</a>", escaped, escaped);

	/* Both read back as they were. */
	xml = read_text(document);
	if (xml != NULL) {
		root = child(xml, 0, "", "a");
		check(strcmp(cs_xml_text(xml, root), text) == 0, "the text reads back", __LINE__);
		check(cs_xml_attribute(xml, root, "v") != NULL && strcmp(cs_xml_attribute(xml, root, "v"), text) == 0, "the attribute reads back", __LINE__);
		cs_xml_free(xml);
	}
	free(document);
	free(escaped);
}

/* X4: CDATA, references, line ends, text around children and escaping. */
static void
test_texts(void)
{
	struct cs_xml *xml;
	char *escaped;
	size_t root;
	size_t node;
	int error;

	/* References of every kind, CDATA marks inside CDATA and line ends. */
	xml = read_text("<a>&lt;&gt;&amp;&quot;&apos;&#65;&#x42;&#x3042;&#128512;<![CDATA[<&>]] ]]>\r\nx\ry\nz&#13;</a>");
	if (xml != NULL) {
		root = child(xml, 0, "", "a");
		check(strcmp(cs_xml_text(xml, root), "<>&\"'AB\xe3\x81\x82\xf0\x9f\x98\x80<&>]] \nx\ny\nz\r") == 0, "references and line ends", __LINE__);
		cs_xml_free(xml);
	}

	/* Text around children is joined; only white space between children is dropped. */
	xml = read_text("<a>one<b>inner</b>two<c/>three</a>");
	if (xml != NULL) {
		root = child(xml, 0, "", "a");
		check(strcmp(cs_xml_text(xml, root), "onetwothree") == 0, "the pieces are joined", __LINE__);
		node = child(xml, root, "", "b");
		check(strcmp(cs_xml_text(xml, node), "inner") == 0, "the child's text", __LINE__);
		cs_xml_free(xml);
	}
	xml = read_text("<a>\n  <b>  </b>\n  <c/>\n</a>");
	if (xml != NULL) {
		root = child(xml, 0, "", "a");
		check(cs_xml_text(xml, root)[0] == '\0', "layout is not text", __LINE__);
		node = child(xml, root, "", "b");
		check(strcmp(cs_xml_text(xml, node), "  ") == 0, "white space of a leaf is text", __LINE__);
		cs_xml_free(xml);
	}

	/* A byte order mark, comments around the root and in text, and no declaration. */
	xml = read_text("\xef\xbb\xbf<?xml version='1.0' encoding='utf-8' standalone='yes'?> <!-- c --> <a>x<!-- - <y> & -->z</a> <!--end-->\n");
	if (xml != NULL) {
		root = child(xml, 0, "", "a");
		check(strcmp(cs_xml_text(xml, root), "xz") == 0, "a comment is skipped", __LINE__);
		cs_xml_free(xml);
	}

	/* Round trips. */
	round_trip("plain");
	round_trip("");
	round_trip("<a href=\"x\">&amp;'</a>");
	round_trip("tab\tline\nreturn\r\ncrlf  ]]> \xe3\x81\x82 \xf0\x9f\x98\x80");

	/* Control bytes and bytes that are no UTF-8 cannot be written. */
	escaped = NULL;
	error = cs_xml_escape("a\x01""b", &escaped);
	check(error == EINVAL && escaped == NULL, "a control byte", __LINE__);
	error = cs_xml_escape("\xff", &escaped);
	check(error == EINVAL && escaped == NULL, "no UTF-8", __LINE__);
}

/* Reads a document of exactly that length that must be refused with that error. */
static void
refused(
	const char *document,
	size_t length,
	int wanted,
	int line)
{
	struct cs_xml *xml;
	char *copy;
	int error;

	/* A copy of exactly the length, so that reading past it is seen. */
	copy = malloc(length + (length == 0));
	memcpy(copy, document, length);
	xml = NULL;
	error = cs_xml_read(copy, length, &xml);
	if (error != wanted)
		printf("error %d\n", error);
	check(error == wanted && xml == NULL, "refused", line);
	cs_xml_free(xml);
	free(copy);
}

#define BAD(document)	refused(document, sizeof(document) - 1, EINVAL, __LINE__)

/* X5: everything that is not well formed. */
static void
test_refused(void)
{
	struct cs_xml *xml;
	int error;

	/* No document at all. */
	BAD("");
	BAD("   ");
	BAD("<!-- only -->");
	BAD("<?xml version=\"1.0\"?>");

	/* Tags that do not match or never end. */
	BAD("<a>");
	BAD("<a></b>");
	BAD("<a></A>");
	BAD("<a><b></a></b>");
	BAD("</a>");
	BAD("<a></a></a>");
	BAD("<a></a x>");
	BAD("<a");
	BAD("<a ");
	BAD("<a/");
	BAD("<a/ >");
	BAD("<");
	BAD("< a/>");
	BAD("<1a/>");
	BAD("<-a/>");

	/* Two roots and text outside the root. */
	BAD("<a/><b/>");
	BAD("<a></a><a></a>");
	BAD("x<a/>");
	BAD("<a/>x");
	BAD("<a/>&lt;");
	BAD("<a/><![CDATA[x]]>");
	BAD("<![CDATA[x]]><a/>");

	/* Bad bytes. */
	BAD("<a>\0</a>");
	BAD("<a>\xff</a>");
	BAD("<a>\xc0\xaf</a>");
	BAD("<a>\xed\xa0\x80</a>");
	BAD("<a>\xf4\x90\x80\x80</a>");
	BAD("<a>\xe3\x81</a>");
	BAD("<a>\x01</a>");
	BAD("<a>\xef\xbf\xbe</a>");

	/* References that are none. */
	BAD("<a>&#0;</a>");
	BAD("<a>&#1;</a>");
	BAD("<a>&#xD800;</a>");
	BAD("<a>&#x110000;</a>");
	BAD("<a>&#99999999999999;</a>");
	BAD("<a>&#;</a>");
	BAD("<a>&#x;</a>");
	BAD("<a>&#X41;</a>");
	BAD("<a>&#4a;</a>");
	BAD("<a>&nbsp;</a>");
	BAD("<a>&lt</a>");
	BAD("<a>&</a>");
	BAD("<a v=\"&foo;\"/>");

	/* Attributes. */
	BAD("<a v/>");
	BAD("<a v=1/>");
	BAD("<a v=\"1/>");
	BAD("<a v=\"<\"/>");
	BAD("<a v=\"1\"w=\"2\"/>");
	BAD("<a v=\"1\" v=\"2\"/>");
	BAD("<a xmlns:p=\"u\" xmlns:q=\"u\" p:v=\"1\" q:v=\"2\"/>");
	BAD("<a xmlns=\"u\" xmlns=\"w\"/>");
	BAD("<a xmlns:p=\"u\" xmlns:p=\"w\"/>");

	/* Name spaces. */
	BAD("<p:a/>");
	BAD("<a p:v=\"1\"/>");
	BAD("<a xmlns:p=\"\"/>");
	BAD("<a xmlns:xmlns=\"u\"/>");
	BAD("<a xmlns:xml=\"u\"/>");
	BAD("<xmlns:a/>");
	BAD("<:a/>");
	BAD("<a:/>");
	BAD("<a:b:c/>");
	BAD("<a xmlns:p=\"u\"><p:1/></a>");
	BAD("<a><b xmlns:p=\"u\"/><p:c/></a>");

	/* Document types, entities, processing instructions and other marks. */
	BAD("<!DOCTYPE a><a/>");
	BAD("<!DOCTYPE a [<!ENTITY x \"y\">]><a>&x;</a>");
	BAD("<a><!ENTITY x \"y\"></a>");
	BAD("<a><!ELEMENT a ANY></a>");
	BAD("<a><?pi x?></a>");
	BAD("<?pi x?><a/>");
	BAD(" <?xml version=\"1.0\"?><a/>");
	BAD("<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><a/>");
	BAD("<?xml version=\"1.0\" encoding=\"UTF-16\"?><a/>");
	BAD("<?xml version=\"1.0\"");
	BAD("<?xml version=1.0?><a/>");
	BAD("<a><!-- no end </a>");
	BAD("<a><![CDATA[x</a>");

	/* A missing argument. */
	xml = NULL;
	error = cs_xml_read(NULL, 0, &xml);
	check(error == EINVAL, "no bytes", __LINE__);
	error = cs_xml_read("<a/>", 4, NULL);
	check(error == EINVAL, "no place for the document", __LINE__);
}

/* Reads a document that must give that result, then frees it. */
static void
limit(
	char *document,
	size_t length,
	int wanted,
	int line)
{
	struct cs_xml *xml;
	struct timespec start;
	struct timespec end;
	double seconds;
	int error;

	/* Reads it and measures the time. */
	xml = NULL;
	clock_gettime(CLOCK_MONOTONIC, &start);
	error = cs_xml_read(document, length, &xml);
	clock_gettime(CLOCK_MONOTONIC, &end);
	seconds = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_nsec - start.tv_nsec) / 1e9;
	if (error != wanted)
		printf("error %d\n", error);
	check(error == wanted, "the limit", line);
	check(seconds < 2.0, "in two seconds", line);
	cs_xml_free(xml);
	free(document);
}

/* That many elements each inside the one before. */
static char *
nested(
	size_t depth,
	size_t *length)
{
	char *document;
	size_t i;
	size_t at;

	document = malloc(depth * 8 + 8);
	at = 0;
	for (i = 0; i < depth; i++, at += 3)
		memcpy(document + at, "<a>", 3);
	for (i = 0; i < depth; i++, at += 4)
		memcpy(document + at, "</a>", 4);
	*length = at;

	/* Succeeded: the caller frees it. */
	return document;
}

/* A root and elements beside each other, that many in all, with white space between. */
static char *
flat(
	size_t count,
	size_t *length)
{
	char *document;
	size_t i;
	size_t at;

	document = malloc(count * 8 + 16);
	memcpy(document, "<r>", 3);
	at = 3;
	for (i = 1; i < count; i++, at += 5)
		memcpy(document + at, "<a/>\n", 5);
	memcpy(document + at, "</r>", 4);
	*length = at + 4;

	/* Succeeded: the caller frees it. */
	return document;
}

/* One element with that many attributes, the last one a declaration. */
static char *
crowded(
	size_t count,
	size_t *length)
{
	char *document;
	size_t i;
	size_t at;

	document = malloc(count * 16 + 32);
	at = (size_t)sprintf(document, "<a");
	for (i = 1; i < count; i++)
		at += (size_t)sprintf(document + at, " a%zu=\"\"", i);
	at += (size_t)sprintf(document + at, " xmlns:z=\"u\"/>");
	*length = at;

	/* Succeeded: the caller frees it. */
	return document;
}

/* X6: one below each limit and one above. */
static void
test_limits(void)
{
	char *document;
	size_t length;

	/* The depth. */
	document = nested(CS_XML_DEPTH, &length);
	limit(document, length, 0, __LINE__);
	document = nested(CS_XML_DEPTH + 1, &length);
	limit(document, length, EMSGSIZE, __LINE__);

	/* The number of elements. */
	document = flat(CS_XML_ELEMENTS, &length);
	limit(document, length, 0, __LINE__);
	document = flat(CS_XML_ELEMENTS + 1, &length);
	limit(document, length, EMSGSIZE, __LINE__);

	/* The attributes of one element. */
	document = crowded(CS_XML_ATTRIBUTES, &length);
	limit(document, length, 0, __LINE__);
	document = crowded(CS_XML_ATTRIBUTES + 1, &length);
	limit(document, length, EMSGSIZE, __LINE__);

	/* The length, filled with a comment. */
	document = malloc(CS_XML_MAX + 1);
	memset(document, ' ', CS_XML_MAX + 1);
	memcpy(document, "<a/><!--", 8);
	memcpy(document + CS_XML_MAX - 3, "-->", 3);
	limit(document, CS_XML_MAX, 0, __LINE__);
	document = malloc(CS_XML_MAX + 1);
	memset(document, ' ', CS_XML_MAX + 1);
	memcpy(document, "<a/>", 4);
	limit(document, CS_XML_MAX + 1, EMSGSIZE, __LINE__);

	/* One long text. */
	document = malloc(CS_XML_MAX);
	memset(document, 'x', CS_XML_MAX);
	memcpy(document, "<a>", 3);
	memcpy(document + CS_XML_MAX - 4, "</a>", 4);
	limit(document, CS_XML_MAX, 0, __LINE__);
}

/* Reads exactly that many bytes of a damaged document; any answer but a crash is good. */
static void
damaged(
	const char *text,
	size_t length)
{
	struct cs_xml *xml;
	const char *space;
	size_t element;
	int error;

	/* Reads it. */
	xml = NULL;
	error = cs_xml_read(text, length, &xml);
	check(error == 0 || error == EINVAL || error == EMSGSIZE, "the error of a damaged document", __LINE__);
	check((error == 0) == (xml != NULL), "a document with no error", __LINE__);

	/* What was read can be walked. */
	if (xml != NULL) {
		for (element = child(xml, 0, NULL, NULL);
		     element != 0;
		     element = child(xml, element, NULL, NULL)) {
			(void)cs_xml_name(xml, element, &space);
			(void)cs_xml_text(xml, element);
			(void)cs_xml_attribute(xml, element, "a");
		}
	}
	cs_xml_free(xml);
}

/* X6: one byte changed in many ways, and every cut. */
static void
test_damaged(void)
{
	static const char *const sources[] = { RFC_QUERY, RFC_MULTIGET, RFC_INITIAL, RFC_CHANGES };
	static const char marks[] = "<>&\"'/=:;!?[]-#x \r\n\0\x80\xc3\xff";
	unsigned state;
	char *copy;
	size_t length;
	size_t at;
	size_t cut;
	int i;

	/* Every cut of every source. */
	for (i = 0; i < 4; i++) {
		length = strlen(sources[i]);
		for (cut = 0; cut < length; cut++) {
			copy = malloc(cut + (cut == 0));
			memcpy(copy, sources[i], cut);
			damaged(copy, cut);
			free(copy);
		}
	}

	/* Twenty thousand changes of one byte, the same ones every run. */
	state = 1;
	for (i = 0; i < 20000; i++) {
		length = strlen(sources[i % 4]);
		copy = malloc(length);
		memcpy(copy, sources[i % 4], length);
		state = state * 1103515245U + 12345U;
		at = (state >> 8) % length;
		state = state * 1103515245U + 12345U;
		if ((i & 4) != 0)
			copy[at] = marks[(state >> 8) % (sizeof(marks) - 1)];
		else
			copy[at] = (char)(state >> 16);
		damaged(copy, length);
		free(copy);
	}
}
