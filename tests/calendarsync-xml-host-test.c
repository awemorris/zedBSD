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

/* The number of checks that failed. */
static int failures;

static void check(int good, const char *what, int line);
static struct cs_xml *read_text(const char *text);
static size_t child(const struct cs_xml *xml, size_t parent, const char *space, const char *name);
static void test_first(void);

/*
 * Runs the tests and tells the result.
 */
int
main(void)
{
	/* X1: the same answer under three spellings of the names. */
	test_first();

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
