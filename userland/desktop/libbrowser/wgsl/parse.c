/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a whole WGSL module: its directives first, then its declarations,
 * constant assertions and empty declarations.
 */

#include "wgsl/parse.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <string.h>

static int module_is_directive(enum wgsl_token_kind kind);
static int module_directive(struct wgsl_parser *parser, uint32_t *made);
static int module_names(struct wgsl_parser *parser, uint32_t *made);
static int module_diagnostic(struct wgsl_parser *parser, uint32_t *made);
static int module_rule(struct wgsl_parser *parser, uint32_t *made);
static int module_declaration(struct wgsl_parser *parser, uint32_t *made);
static int module_alias(struct wgsl_parser *parser, uint32_t *made);
static int module_const_assert(struct wgsl_parser *parser, uint32_t *made);
static int module_name(struct wgsl_parser *parser, uint32_t *name);

/*
 * Reads a whole module into the parser's array and gives its MODULE node,
 * which is the last one made.
 */
int
wgsl_parse_module(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list directives;
	struct wgsl_list declarations;
	enum wgsl_token_kind kind;
	uint32_t one;
	int directive;
	int status;

	memset(&directives, 0, sizeof(directives));
	memset(&declarations, 0, sizeof(declarations));

	/* The directives come before anything else, even an empty declaration. */
	for (;;) {
		kind = wgsl_parse_peek(parser);
		directive = module_is_directive(kind);
		if (directive == 0)
			break;

		status = module_directive(parser, &one);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &directives, one);
	}

	/* Each declaration ends with a ';', and a lone ';' is nothing. */
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_END)
			break;
		if (kind == WGSL_TOKEN_SEMICOLON) {
			wgsl_parse_advance(parser);
			continue;
		}

		status = module_declaration(parser, &one);
		if (status != 0)
			return status;
		status = wgsl_parse_expect(parser, WGSL_TOKEN_SEMICOLON);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &declarations, one);
	}

	/* The module covers the whole source, the END included. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_MODULE;
	node.last = parser->position;
	node.a = directives.first;
	node.b = declarations.first;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the module is read. */
	return 0;
}

/*
 * Reads one name into a WORD node, which refers to nothing.
 */
int
wgsl_parse_word(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t name;
	int status;

	/* A word is one name token. */
	status = module_name(parser, &name);
	if (status != 0)
		return status;

	/* Nothing is below it. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_WORD;
	node.token = name;
	node.first = name;
	node.last = name;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the word is read. */
	return 0;
}

/*
 * Reads "(severity, rule)" of a diagnostic directive or attribute, a ','
 * allowed before the ')'.  words is the two WORD nodes, the severity first.
 */
int
wgsl_parse_diagnostic(
	struct wgsl_parser *parser,
	struct wgsl_list *words)
{
	enum wgsl_token_kind kind;
	uint32_t severity;
	uint32_t rule;
	int status;

	/* The '(', the severity and the ',' come first. */
	status = wgsl_parse_expect(parser, WGSL_TOKEN_PARENTHESIS_LEFT);
	if (status != 0)
		return status;
	status = wgsl_parse_word(parser, &severity);
	if (status != 0)
		return status;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_COMMA);
	if (status != 0)
		return status;

	/* The rule may be a name of two parts. */
	status = module_rule(parser, &rule);
	if (status != 0)
		return status;

	/* A ',' may follow the last one. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_COMMA)
		wgsl_parse_advance(parser);
	status = wgsl_parse_expect(parser, WGSL_TOKEN_PARENTHESIS_RIGHT);
	if (status != 0)
		return status;

	/* The two words are a list, which an attribute keeps as its arguments. */
	words->first = 0;
	words->last = 0;
	words->count = 0;
	wgsl_parse_append(parser, words, severity);
	wgsl_parse_append(parser, words, rule);

	/* Succeeded: both names are read. */
	return 0;
}

/*
 * Reads one const, override, let or var declaration up to, not including,
 * the ';'.  attributes is the first of the attributes before it, or 0.
 */
int
wgsl_parse_value(
	struct wgsl_parser *parser,
	uint32_t attributes,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list template_list;
	const struct wgsl_node *attribute;
	enum wgsl_token_kind keyword;
	enum wgsl_token_kind kind;
	enum wgsl_node_kind node_kind;
	uint32_t start;
	uint32_t name;
	uint32_t type;
	uint32_t value;
	int required;
	int status;

	/* The keyword gives the kind of the declaration; const and let must have a value. */
	keyword = wgsl_parse_peek(parser);
	required = 0;
	switch (keyword) {
	case WGSL_TOKEN_CONST:
		node_kind = WGSL_NODE_CONST;
		required = 1;
		break;
	case WGSL_TOKEN_OVERRIDE:
		node_kind = WGSL_NODE_OVERRIDE;
		break;
	case WGSL_TOKEN_LET:
		node_kind = WGSL_NODE_LET;
		required = 1;
		break;
	case WGSL_TOKEN_VAR:
		node_kind = WGSL_NODE_VAR;
		break;
	default:
		status = wgsl_parse_unexpected(parser, "a declaration");
		return status;
	}
	start = parser->position;
	wgsl_parse_advance(parser);

	/* A var may name its address space and access in a template list. */
	template_list.first = 0;
	kind = wgsl_parse_peek(parser);
	if (keyword == WGSL_TOKEN_VAR && kind == WGSL_TOKEN_TEMPLATE_START) {
		status = wgsl_parse_template(parser, &template_list);
		if (status != 0)
			return status;
	}

	/* Passes the name being declared. */
	status = module_name(parser, &name);
	if (status != 0)
		return status;

	/* The type, after a ':', may be left to the value. */
	type = 0;
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_COLON) {
		wgsl_parse_advance(parser);
		status = wgsl_parse_type(parser, &type);
		if (status != 0)
			return status;
	}

	/* The value, after a '='. */
	value = 0;
	kind = wgsl_parse_peek(parser);
	if (required != 0 || kind == WGSL_TOKEN_ASSIGN) {
		status = wgsl_parse_expect(parser, WGSL_TOKEN_ASSIGN);
		if (status != 0)
			return status;
		status = wgsl_parse_expression(parser, &value);
		if (status != 0)
			return status;
	}

	/* The declaration is named by its name and ends before the ';'. */
	memset(&node, 0, sizeof(node));
	node.kind = (uint16_t)node_kind;
	node.token = name;
	node.first = start;
	node.last = parser->position - 1U;
	node.attributes = attributes;
	node.a = template_list.first;
	node.b = type;
	node.c = value;

	/* The declaration begins at its first attribute when it has one. */
	if (attributes != 0) {
		attribute = wb_vector_at(&parser->nodes, attributes);
		node.first = attribute->first;
	}
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the declaration is read. */
	return 0;
}

/* Whether a token begins a directive. */
static int
module_is_directive(
	enum wgsl_token_kind kind)
{
	if (kind == WGSL_TOKEN_ENABLE)
		return 1;
	if (kind == WGSL_TOKEN_REQUIRES)
		return 1;
	if (kind == WGSL_TOKEN_DIAGNOSTIC)
		return 1;

	/* Anything else is no directive. */
	return 0;
}

/* Reads one enable, requires or diagnostic directive with its ';'. */
static int
module_directive(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	enum wgsl_token_kind kind;
	int status;

	/* The diagnostic directive has its own form. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_DIAGNOSTIC)
		status = module_diagnostic(parser, made);
	else
		status = module_names(parser, made);
	if (status != 0)
		return status;

	/* Succeeded: the directive is read. */
	return 0;
}

/* Reads "enable a, b;" or "requires a, b;"; which names mean something is for a later stage. */
static int
module_names(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list words;
	enum wgsl_token_kind keyword;
	enum wgsl_token_kind kind;
	uint32_t start;
	uint32_t word;
	uint32_t last;
	int status;

	/* Passes the keyword, which says which directive this is. */
	keyword = wgsl_parse_peek(parser);
	start = parser->position;
	wgsl_parse_advance(parser);

	/* One name at least, and a ',' may follow the last. */
	memset(&words, 0, sizeof(words));
	for (;;) {
		status = wgsl_parse_word(parser, &word);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &words, word);

		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_COMMA)
			break;
		wgsl_parse_advance(parser);
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_SEMICOLON)
			break;
	}
	/* The directive ends before its ';'. */
	last = parser->position - 1U;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_SEMICOLON);
	if (status != 0)
		return status;

	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_ENABLE;
	if (keyword == WGSL_TOKEN_REQUIRES)
		node.kind = WGSL_NODE_REQUIRES;
	node.token = start;
	node.first = start;
	node.last = last;
	node.a = words.first;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the names are read. */
	return 0;
}

/* Reads "diagnostic(severity, rule);". */
static int
module_diagnostic(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list words;
	struct wgsl_node *severity;
	uint32_t start;
	uint32_t rule;
	uint32_t last;
	int status;

	/* Passes the keyword and reads the two names in parentheses. */
	start = parser->position;
	wgsl_parse_advance(parser);
	status = wgsl_parse_diagnostic(parser, &words);
	if (status != 0)
		return status;

	/* The directive ends before its ';'. */
	last = parser->position - 1U;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_SEMICOLON);
	if (status != 0)
		return status;

	/* The directive names its two words apart, so they are not left as a list. */
	severity = wb_vector_at(&parser->nodes, words.first);
	rule = severity->next;
	severity->next = 0;

	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_DIAGNOSTIC;
	node.token = start;
	node.first = start;
	node.last = last;
	node.a = words.first;
	node.b = rule;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the directive is read. */
	return 0;
}

/* Reads the name of a diagnostic rule, "name" or "name.name". */
static int
module_rule(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	enum wgsl_token_kind kind;
	uint32_t name;
	uint32_t second;
	int status;

	/* The first part is a name. */
	status = module_name(parser, &name);
	if (status != 0)
		return status;

	/* The part after a '.' is a word below the first, so it is made first. */
	second = 0;
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_PERIOD) {
		wgsl_parse_advance(parser);
		status = wgsl_parse_word(parser, &second);
		if (status != 0)
			return status;
	}

	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_WORD;
	node.token = name;
	node.first = name;
	node.last = parser->position - 1U;
	node.a = second;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the rule is read. */
	return 0;
}

/* Reads one declaration or constant assertion, up to its ';'. */
static int
module_declaration(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	const struct wgsl_token *token;
	enum wgsl_token_kind kind;
	int status;

	/* The first token names the declaration. */
	kind = wgsl_parse_peek(parser);
	switch (kind) {
	case WGSL_TOKEN_ALIAS:
		status = module_alias(parser, made);
		break;
	case WGSL_TOKEN_CONST:
	case WGSL_TOKEN_OVERRIDE:
	case WGSL_TOKEN_VAR:
		status = wgsl_parse_value(parser, 0U, made);
		break;
	case WGSL_TOKEN_CONST_ASSERT:
		status = module_const_assert(parser, made);
		break;
	case WGSL_TOKEN_ENABLE:
	case WGSL_TOKEN_REQUIRES:
	case WGSL_TOKEN_DIAGNOSTIC:
		token = &parser->tokens[parser->position];
		wgsl_error_set(parser->error, token->offset, token->length, "a directive must come before every declaration");
		return EINVAL;
	default:
		status = wgsl_parse_unexpected(parser, "a declaration");
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the declaration is read. */
	return 0;
}

/* Reads "alias name = type". */
static int
module_alias(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t start;
	uint32_t name;
	uint32_t type;
	int status;

	/* Passes the keyword, the name, the '=' and the type. */
	start = parser->position;
	wgsl_parse_advance(parser);
	status = module_name(parser, &name);
	if (status != 0)
		return status;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_ASSIGN);
	if (status != 0)
		return status;
	status = wgsl_parse_type(parser, &type);
	if (status != 0)
		return status;

	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_ALIAS;
	node.token = name;
	node.first = start;
	node.last = parser->position - 1U;
	node.a = type;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the alias is read. */
	return 0;
}

/* Reads "const_assert expression". */
static int
module_const_assert(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t start;
	uint32_t condition;
	int status;

	/* Passes the keyword and reads the condition. */
	start = parser->position;
	wgsl_parse_advance(parser);
	status = wgsl_parse_expression(parser, &condition);
	if (status != 0)
		return status;

	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_CONST_ASSERT;
	node.token = start;
	node.first = start;
	node.last = parser->position - 1U;
	node.a = condition;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the assertion is read. */
	return 0;
}

/* Passes a name, which no keyword is, and gives its token. */
static int
module_name(
	struct wgsl_parser *parser,
	uint32_t *name)
{
	enum wgsl_token_kind kind;
	int status;

	/* Refuses anything but a name. */
	kind = wgsl_parse_peek(parser);
	if (kind != WGSL_TOKEN_IDENTIFIER) {
		status = wgsl_parse_unexpected(parser, "a name");
		return status;
	}
	*name = parser->position;
	wgsl_parse_advance(parser);

	/* Succeeded: the name is passed. */
	return 0;
}
