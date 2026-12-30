/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The XML of a WebDAV answer (xml.c).  The text comes from a server, so what
 * is not well formed is refused, and so is a document type: nothing here
 * expands an entity the text declares.
 */

#ifndef CALENDARSYNC_XML_H
#define CALENDARSYNC_XML_H

#include <stddef.h>

/* The limits of a document that is read. */
#define CS_XML_MAX		(16U * 1024U * 1024U)
#define CS_XML_DEPTH		32U
#define CS_XML_ELEMENTS		200000U
#define CS_XML_ATTRIBUTES	32U

/* An XML document that was read.  Elements are numbers in the order of the document; 0 is the document itself. */
struct cs_xml;

int cs_xml_read(const void *bytes, size_t length, struct cs_xml **xml);							/* EINVAL, EMSGSIZE, ENOMEM */
void cs_xml_free(struct cs_xml *xml);
size_t cs_xml_next(const struct cs_xml *xml, size_t parent, const char *space, const char *name, size_t after);		/* the next child after that one (0: the first); name NULL: any; 0: no more */
const char *cs_xml_name(const struct cs_xml *xml, size_t element, const char **space);
const char *cs_xml_text(const struct cs_xml *xml, size_t element);							/* the text right in it, joined; "" for none */
const char *cs_xml_attribute(const struct cs_xml *xml, size_t element, const char *name);				/* of no name space; NULL: it has none */
int cs_xml_escape(const char *text, char **escaped);									/* for text and for attributes in double quotes; ENOMEM, EINVAL for a control byte */

#endif
