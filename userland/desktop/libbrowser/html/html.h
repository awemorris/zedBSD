/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HTML parsing (plan/ws074/design.md §3): the input stream, the tokenizer
 * of the WHATWG HTML Standard and, later, the tree builder and the
 * serializer.
 *
 * The input is UTF-16 code units, already decoded from the document's
 * encoding, so script-inserted text (document.write) goes in as it is.
 * The tokenizer is pulled by its consumer one token at a time; when the
 * input runs out before the stream is closed it reports that it needs more
 * and resumes where it stopped.
 */

#ifndef KEILAND_BROWSER_HTML_H
#define KEILAND_BROWSER_HTML_H

#include "base/base.h"

/* How many parse errors a tokenizer remembers by kind (it counts them all). */
#define HTML_ERRORS_KEPT 64U

/*
 * The kinds of token the tokenizer hands out.
 *
 * HTML_TOKEN_NONE means the input ran out before the stream was closed:
 * append more and ask again.
 */
enum html_token_type {
	HTML_TOKEN_NONE,
	HTML_TOKEN_DOCTYPE,
	HTML_TOKEN_START_TAG,
	HTML_TOKEN_END_TAG,
	HTML_TOKEN_COMMENT,
	HTML_TOKEN_CHARACTERS,
	HTML_TOKEN_EOF
};

/*
 * The states the consumer of the tokenizer may switch it to (the tree
 * builder does after <title>, <script> and the like).
 */
enum html_tokenizer_start {
	HTML_TOKENIZE_DATA,
	HTML_TOKENIZE_RCDATA,
	HTML_TOKENIZE_RAWTEXT,
	HTML_TOKENIZE_SCRIPT_DATA,
	HTML_TOKENIZE_PLAINTEXT,
	HTML_TOKENIZE_CDATA_SECTION
};

/*
 * The text a parser reads, in UTF-16 code units.
 *
 * Network carriage returns are normalized as text is appended; raw inserted
 * text is normalized when the tokenizer reads it. CR LF and lone CR become LF.
 * position is how far the tokenizer has read; closed says the source has ended.
 * after_cr suppresses an LF following the last appended network CR.
 */
struct html_input {
	struct wb_units units;
	size_t position;
	int closed;
	int after_cr;
	/* The read position after a raw inserted CR, or SIZE_MAX when none waits. */
	size_t inserted_cr;
};

/*
 * One attribute of a tag token.
 *
 * dropped marks an attribute whose name repeated an earlier one's; the
 * standard drops it, and the consumer must skip it.
 */
struct html_token_attribute {
	struct wb_units name;
	struct wb_units value;
	int dropped;
};

/*
 * A token, owned by the tokenizer and good until the next call.
 *
 * Tags carry name (lowercase), attributes and self_closing; DOCTYPEs carry
 * name, the identifiers and force_quirks, each with a flag saying whether
 * it was present at all; comments and character runs carry data.
 */
struct html_token {
	enum html_token_type type;
	struct wb_units name;
	struct wb_units data;
	struct wb_units public_id;
	struct wb_units system_id;
	int has_name;
	int has_public_id;
	int has_system_id;
	int force_quirks;
	int self_closing;
	struct html_token_attribute *attributes;
	size_t attribute_count;
	size_t attribute_capacity;
};

/*
 * The tokenizer: its state machine, the token it is building and the run
 * of characters it has not handed out yet.
 */
struct html_tokenizer {
	/* The text read and where the state machine stands. */
	struct html_input *input;
	int state;
	int return_state;

	/* The tag, comment or DOCTYPE being built, and whether it is complete. */
	struct html_token current;
	int current_ready;

	/* The characters not yet handed out, as a token of their own. */
	struct html_token characters;

	/* The standard's temporary buffer and the numeric reference's value. */
	struct wb_units temporary;
	uint32_t reference_code;

	/* The last start tag's name, which an end tag in RCDATA and the like must match. */
	struct wb_units last_start_tag;

	/* Whether a CDATA section may open (the tree builder is in foreign content). */
	int allow_cdata;

	/* The size of the last code point read, for reconsuming it. */
	size_t last_width;

	/* Whether end of file was reached, and whether the characters were handed out (to be emptied next call). */
	int eof_emitted;
	int characters_out;

	/* The first input position whose code point has not been checked for input stream errors. */
	size_t checked_position;

	/* How many parse errors there were, and the kinds of the first ones. */
	size_t error_count;
	int errors[HTML_ERRORS_KEPT];

	/* Whether memory ran out; the tokenizer then only reports end of file. */
	int failed;
};

struct dom_document;
struct dom_element;
struct dom_node;
struct html_parser;
struct vm_cover;
struct vm_heap;

/*
 * What the parser calls when a script element's end tag is parsed (the
 * standard's "prepare the script element" from the parser): the page runs
 * the script there, while the parser waits. Returns zero or ENOMEM; a fatal
 * allocation failure stops the parser instead of silently losing the write.
 * line and column (1-based, in UTF-16 units) are where the script's text
 * starts in the parser's input: right after the start tag's ">".
 * cover is that of the script whose write brought the element, or none
 * (vm/gc.h): the parser uses no cell after the call that it does not keep.
 */
typedef int (*html_script_hook)(struct vm_cover cover, void *context, struct dom_element *script, uint32_t line, uint32_t column);

/*
 * What the parser calls when it inserts an img element into the document's
 * tree, its attributes set (the standard's "update the image data", run
 * as the parser sets them): the page starts loading its image there, so
 * that its load or error event follows even when a script takes it out
 * before a layout. Runs no script. Returns zero or ENOMEM.
 */
typedef int (*html_image_hook)(void *context, struct dom_element *image);

/*
 * What the parser calls when it inserts a meta element into the document's
 * tree, its attributes set: the page reads the pragma it gives (a policy of
 * the document's).  Runs no script.  Returns zero or ENOMEM.
 */
typedef int (*html_meta_hook)(void *context, struct dom_element *meta);

/*
 * What the parser calls when it closes a style element in the document's tree,
 * its child text complete: the page judges it against Content-Security-Policy
 * and queues its load or error event.  Runs no script.  Returns zero or ENOMEM.
 */
typedef int (*html_style_hook)(void *context, struct dom_element *style);

/*
 * What the parser calls when an element of a whole document's parse is closed
 * (popped off the stack of open elements), its content complete: the page
 * learns that what a <link rel=expect> names has been parsed.  Runs no script.
 */
typedef void (*html_close_hook)(void *context, struct dom_element *element);

/* The input stream (input.c). */
void html_input_init(struct html_input *input);
int html_input_append(struct html_input *input, const uint16_t *units, size_t length);
void html_input_close(struct html_input *input);
void html_input_release(struct html_input *input);

/* The tokenizer (tokenizer.c). */
void html_tokenizer_init(struct html_tokenizer *tokenizer, struct html_input *input);
void html_tokenizer_release(struct html_tokenizer *tokenizer);
void html_tokenizer_set_state(struct html_tokenizer *tokenizer, enum html_tokenizer_start state);
int html_tokenizer_set_last_start_tag(struct html_tokenizer *tokenizer, const uint16_t *name, size_t length);
enum html_token_type html_tokenizer_next(struct html_tokenizer *tokenizer, const struct html_token **token);
const char *html_error_name(int error);

/* The tree builder (parser.c). */
int html_parser_create(struct html_parser **parser, struct dom_document *document, int scripting);
int html_parser_create_fragment(struct html_parser **parser, struct dom_element *context, int scripting);
struct dom_element *html_parser_fragment_root(const struct html_parser *parser);
/*
 * Gives a fragment parser's nodes the custom element registry of place, the node the fragment goes into (NULL: the
 * context); called before the first feed.
 */
void html_parser_set_registry_place(struct html_parser *parser, const struct dom_node *place);
void html_parser_set_script_hook(struct html_parser *parser, html_script_hook hook, void *context);
void html_parser_set_image_hook(struct html_parser *parser, html_image_hook hook, void *context);
void html_parser_set_meta_hook(struct html_parser *parser, html_meta_hook hook, void *context);
void html_parser_set_style_hook(struct html_parser *parser, html_style_hook hook, void *context);
void html_parser_set_close_hook(struct html_parser *parser, html_close_hook hook, void *context);
/* Tells whether an element is on the parser's stack of open elements (its end has not been parsed). */
int html_parser_is_open(const struct html_parser *parser, const struct dom_element *element);
/* Marks the input as markup the browser made itself, whose own style attributes no policy is asked about. */
void html_parser_set_own_markup(struct html_parser *parser);
void html_parser_set_shadow_roots(struct html_parser *parser, int allow);
void html_parser_set_detached(struct html_parser *parser);
/* Marks the parser's whole input as written by scripts (a document.open stream), so that no script's text has a place in a source. */
void html_parser_set_written(struct html_parser *parser);
int html_parser_begin_text(struct html_parser *parser);
/* Owned parsers are traced by their Window, rather than permanently rooting it. */
void html_parser_transfer_ownership(struct html_parser *parser);
void html_parser_trace_owned(struct vm_heap *heap, struct html_parser *parser);
void html_parser_destroy(struct html_parser *parser);
int html_parser_feed(struct html_parser *parser, const uint16_t *units, size_t length);
int html_parser_feed_covered(struct vm_cover cover, struct html_parser *parser, const uint16_t *units, size_t length);
int html_parser_write_covered(struct vm_cover cover, struct html_parser *parser, const uint16_t *units, size_t length);
int html_parser_finish(struct html_parser *parser);
void html_parser_abort(struct html_parser *parser);
int html_parser_aborted(const struct html_parser *parser);
int html_parser_active(const struct html_parser *parser);
size_t html_parser_errors(const struct html_parser *parser);
int html_parser_running_script(const struct html_parser *parser);
/*
 * A script hook stops the parser at a script it waits for (block); the script then runs between unblock, which puts
 * the insertion point where the parser stopped, and resume, which parses on.
 */
void html_parser_block(struct html_parser *parser);
int html_parser_write_waiting(struct vm_cover cover, struct html_parser *parser, const uint16_t *units, size_t length);
int html_parser_blocked(const struct html_parser *parser);
int html_parser_written(const struct html_parser *parser);
void html_parser_unblock(struct html_parser *parser);
int html_parser_resume(struct html_parser *parser);

#endif
