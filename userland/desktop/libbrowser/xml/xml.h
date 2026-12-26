/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Immutable native XML records borrow only storage owned by their parsing model. */

#ifndef KEILAND_BROWSER_XML_H
#define KEILAND_BROWSER_XML_H

#include "base/base.h"

/* Real XML tree records preserve characters and processing instructions before DOM projection. */
enum xml_node_type {
	XML_DOCUMENT,
	XML_ELEMENT,
	XML_TEXT,
	XML_CDATA,
	XML_COMMENT,
	XML_PI,
	XML_DOCTYPE
};

/* One immutable UTF16 view remains valid until the entire owning model is destroyed. */
struct xml_units {
	const uint16_t *data;
	size_t length;
};

/* An actual attribute keeps its qualified and expanded names and normalized value. */
struct xml_attribute {
	struct xml_attribute *next;
	struct xml_units name;
	struct xml_units prefix;
	struct xml_units local;
	struct xml_units uri;
	struct xml_units value;
	/* The next namespace declaration of the same element (only a declaration is in that list). */
	struct xml_attribute *next_declaration;
};

/* Each stable arena record is one actual tree node; parent and child edges never cross model lifetimes. */
struct xml_node {
	int type;
	struct xml_node *parent;
	struct xml_node *first_child;
	struct xml_node *last_child;
	struct xml_node *next;
	struct xml_units name;
	struct xml_units prefix;
	struct xml_units local;
	struct xml_units uri;
	struct xml_units value;
	struct xml_attribute *attributes;
	struct xml_attribute *last_attribute;
	/* The element's namespace declarations, and how many are in scope at it. */
	struct xml_attribute *declarations;
	unsigned declared;
};

/* One parse owns normalized input, every immutable record and all decoded entity values. */
struct xml_document {
	struct wb_arena arena;
	struct wb_units input;
	struct xml_node node;
	struct xml_units version;
	struct xml_units encoding;
	struct xml_units standalone;
	struct xml_units xml_uri;
	struct xml_units xmlns_uri;
	size_t records;
};

/* A rejected parse identifies its normalized UTF16 position without publishing a partial tree. */
struct xml_error {
	size_t offset;
	int status;
};

/* The input was decoded before parsing, so any well-formed declared encoding name is accepted. */
#define XML_PARSE_DECODED	0x1U
/* On a non-ENOMEM parse failure, publish the partial tree built so far instead of destroying it. */
#define XML_PARSE_PARTIAL	0x2U

/* Successful parse publishes one owning model; every failure leaves *document NULL. */
int xml_document_parse(struct xml_document **document, const unsigned char *bytes, size_t length, struct xml_error *error);
int xml_document_parse_flags(struct xml_document **document, const unsigned char *bytes, size_t length, unsigned flags, struct xml_error *error);
void xml_document_destroy(struct xml_document *document);

/* Tells whether the units spell an XML Name (a name start character and then name characters, colons anywhere). */
int xml_name_is_valid(const uint16_t *units, size_t length);

#endif
