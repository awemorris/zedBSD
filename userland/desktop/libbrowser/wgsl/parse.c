/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a whole WGSL module: its directives first, then its declarations
 * (aliases, values, structures and functions), constant assertions and empty
 * declarations, and the attributes that stand before things.
 *
 * Which names an attribute may hold, and what it may be put on beyond what the
 * grammar says, is for a later stage.
 */

#include "wgsl/parse.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How the arguments of an attribute are read. */
enum module_arguments {
	MODULE_ARGUMENTS_NONE,		/* no parentheses at all */
	MODULE_ARGUMENTS_EXPRESSIONS,
	MODULE_ARGUMENTS_NAMES,
	MODULE_ARGUMENTS_CONTROL	/* (severity, rule), as a diagnostic directive */
};

/* An attribute's name, and the arguments it takes. */
struct module_attribute_form {
	const char *name;
	enum module_arguments arguments;
	uint32_t minimum;
	uint32_t maximum;
};

/* The attributes, in the order of enum wgsl_attribute. */
static const struct module_attribute_form module_attributes[WGSL_ATTRIBUTE_COUNT] = {
	{ "align", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 1U },
	{ "binding", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 1U },
	{ "blend_src", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 1U },
	{ "builtin", MODULE_ARGUMENTS_NAMES, 1U, 1U },
	{ "compute", MODULE_ARGUMENTS_NONE, 0U, 0U },
	{ "const", MODULE_ARGUMENTS_NONE, 0U, 0U },
	{ "diagnostic", MODULE_ARGUMENTS_CONTROL, 2U, 2U },
	{ "fragment", MODULE_ARGUMENTS_NONE, 0U, 0U },
	{ "group", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 1U },
	{ "id", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 1U },
	{ "interpolate", MODULE_ARGUMENTS_NAMES, 1U, 2U },
	{ "invariant", MODULE_ARGUMENTS_NONE, 0U, 0U },
	{ "location", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 1U },
	{ "must_use", MODULE_ARGUMENTS_NONE, 0U, 0U },
	{ "size", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 1U },
	{ "subgroup_size", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 1U },
	{ "vertex", MODULE_ARGUMENTS_NONE, 0U, 0U },
	{ "workgroup_size", MODULE_ARGUMENTS_EXPRESSIONS, 1U, 3U }
};

static int module_is_directive(enum wgsl_token_kind kind);
static int module_directive(struct wgsl_parser *parser, uint32_t *made);
static int module_names(struct wgsl_parser *parser, uint32_t *made);
static int module_diagnostic(struct wgsl_parser *parser, uint32_t *made);
static int module_rule(struct wgsl_parser *parser, uint32_t *made);
static int module_declaration(struct wgsl_parser *parser, uint32_t *made, int *ends);
static int module_alias(struct wgsl_parser *parser, uint32_t *made);
static int module_struct(struct wgsl_parser *parser, uint32_t *made);
static int module_function(struct wgsl_parser *parser, uint32_t start, uint32_t attributes, uint32_t *made);
static int module_typed_name(struct wgsl_parser *parser, enum wgsl_node_kind kind, uint32_t *made);
static int module_result(struct wgsl_parser *parser, uint32_t *made);
static int module_attribute(struct wgsl_parser *parser, uint32_t *seen, uint32_t *made);
static int module_attribute_name(struct wgsl_parser *parser, enum wgsl_attribute *attribute);
static int module_attribute_arguments(struct wgsl_parser *parser, const struct module_attribute_form *form, uint32_t name, struct wgsl_list *arguments);
static int module_attribute_words(struct wgsl_parser *parser, struct wgsl_list *words);
static int module_attribute_count(struct wgsl_parser *parser, const struct module_attribute_form *form, uint32_t name);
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
	int ends;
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

	/* Each declaration but a structure or a function ends with a ';', and a lone ';' is nothing. */
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_END)
			break;
		if (kind == WGSL_TOKEN_SEMICOLON) {
			wgsl_parse_advance(parser);
			continue;
		}

		/* A declaration says whether a ';' follows it. */
		ends = 0;
		status = module_declaration(parser, &one, &ends);
		if (status != 0)
			return status;
		if (ends != 0) {
			status = wgsl_parse_expect(parser, WGSL_TOKEN_SEMICOLON);
			if (status != 0)
				return status;
		}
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
 * Reads the attributes that stand here, none or more.
 *
 * *first is set to the first of their list, or 0.  One attribute may not stand
 * twice on the same thing, except diagnostic.
 */
int
wgsl_parse_attributes(
	struct wgsl_parser *parser,
	uint32_t *first)
{
	struct wgsl_list attributes;
	enum wgsl_token_kind kind;
	uint32_t seen;
	uint32_t one;
	int status;

	/* Each '@' begins one. */
	memset(&attributes, 0, sizeof(attributes));
	seen = 0;
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_AT)
			break;

		/* Reads one attribute and adds it. */
		status = module_attribute(parser, &seen, &one);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &attributes, one);
	}
	*first = attributes.first;

	/* Succeeded: the attributes are read. */
	return 0;
}

/*
 * Refuses the token at the position, before which the attributes just read
 * may not stand.
 *
 * Gives EINVAL.
 */
int
wgsl_parse_attribute_misplaced(
	struct wgsl_parser *parser)
{
	enum wgsl_token_kind kind;
	const char *name;
	char text[WGSL_ERROR_TEXT];
	int status;

	/* The text names what stands after the attributes. */
	kind = wgsl_parse_peek(parser);
	name = wgsl_token_name(kind);
	snprintf(text, sizeof(text), "an attribute cannot stand before %s", name);
	status = wgsl_parse_refuse(parser, parser->position, text);
	return status;
}

/*
 * Refuses the source, the error being about one token.
 *
 * Gives EINVAL.
 */
int
wgsl_parse_refuse(
	struct wgsl_parser *parser,
	uint32_t token,
	const char *text)
{
	const struct wgsl_token *found;

	/* The error covers the token. */
	found = &parser->tokens[token];
	wgsl_error_set(parser->error, found->offset, found->length, text);
	return EINVAL;
}

/*
 * Reads "const_assert expression" up to, not including, the ';'.
 */
int
wgsl_parse_const_assert(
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

	/* The node covers the keyword and the condition. */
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

/*
 * Reads one declaration or constant assertion, up to its ';'.  *ends is set to
 * whether a ';' must follow it.
 */
static int
module_declaration(
	struct wgsl_parser *parser,
	uint32_t *made,
	int *ends)
{
	enum wgsl_token_kind kind;
	uint32_t start;
	uint32_t attributes;
	int status;

	/* Attributes stand before a function, a var or an override only. */
	start = parser->position;
	attributes = 0;
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_AT) {
		status = wgsl_parse_attributes(parser, &attributes);
		if (status != 0)
			return status;
		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_FN && kind != WGSL_TOKEN_VAR && kind != WGSL_TOKEN_OVERRIDE) {
			status = wgsl_parse_attribute_misplaced(parser);
			return status;
		}
	}

	/* The first token names the declaration. */
	*ends = 1;
	switch (kind) {
	case WGSL_TOKEN_ALIAS:
		status = module_alias(parser, made);
		break;
	case WGSL_TOKEN_CONST:
	case WGSL_TOKEN_OVERRIDE:
	case WGSL_TOKEN_VAR:
		status = wgsl_parse_value(parser, attributes, made);
		break;
	case WGSL_TOKEN_CONST_ASSERT:
		status = wgsl_parse_const_assert(parser, made);
		break;
	case WGSL_TOKEN_STRUCT:
		*ends = 0;
		status = module_struct(parser, made);
		break;
	case WGSL_TOKEN_FN:
		*ends = 0;
		status = module_function(parser, start, attributes, made);
		break;
	case WGSL_TOKEN_ENABLE:
	case WGSL_TOKEN_REQUIRES:
	case WGSL_TOKEN_DIAGNOSTIC:
		status = wgsl_parse_refuse(parser, parser->position, "a directive must come before every declaration");
		break;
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

/* Reads "struct name { member, ... }", which has a member at least. */
static int
module_struct(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list members;
	enum wgsl_token_kind kind;
	uint32_t start;
	uint32_t name;
	uint32_t member;
	int status;

	/* Passes the keyword, the name and the '{'. */
	start = parser->position;
	wgsl_parse_advance(parser);
	status = module_name(parser, &name);
	if (status != 0)
		return status;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_BRACE_LEFT);
	if (status != 0)
		return status;

	/* A ',' separates the members and may follow the last. */
	memset(&members, 0, sizeof(members));
	for (;;) {
		if (members.count >= WGSL_MAX_MEMBERS) {
			status = wgsl_parse_refuse(parser, parser->position, "a structure cannot have more than 1023 members");
			return status;
		}
		status = module_typed_name(parser, WGSL_NODE_MEMBER, &member);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &members, member);

		/* Without a comma the list ends here. */
		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_COMMA)
			break;
		wgsl_parse_advance(parser);
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_BRACE_RIGHT)
			break;
	}
	status = wgsl_parse_expect(parser, WGSL_TOKEN_BRACE_RIGHT);
	if (status != 0)
		return status;

	/* The structure ends at its '}'. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_STRUCT;
	node.token = name;
	node.first = start;
	node.last = parser->position - 1U;
	node.a = members.first;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the structure is read. */
	return 0;
}

/* Reads "fn name(parameter, ...) -> result body", the attributes before it read already. */
static int
module_function(
	struct wgsl_parser *parser,
	uint32_t start,
	uint32_t attributes,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list parameters;
	enum wgsl_token_kind kind;
	uint32_t name;
	uint32_t parameter;
	uint32_t result;
	uint32_t body;
	int status;

	/* Passes the keyword, the name and the '('. */
	wgsl_parse_advance(parser);
	status = module_name(parser, &name);
	if (status != 0)
		return status;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_PARENTHESIS_LEFT);
	if (status != 0)
		return status;

	/* The parameters, which a ',' separates and may follow. */
	memset(&parameters, 0, sizeof(parameters));
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_PARENTHESIS_RIGHT)
			break;
		if (parameters.count >= WGSL_MAX_PARAMETERS) {
			status = wgsl_parse_refuse(parser, parser->position, "a function cannot have more than 255 parameters");
			return status;
		}
		status = module_typed_name(parser, WGSL_NODE_PARAMETER, &parameter);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, &parameters, parameter);

		/* Without a comma the list ends here. */
		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_COMMA)
			break;
		wgsl_parse_advance(parser);
	}
	status = wgsl_parse_expect(parser, WGSL_TOKEN_PARENTHESIS_RIGHT);
	if (status != 0)
		return status;

	/* The result type, after a "->". */
	result = 0;
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_ARROW) {
		wgsl_parse_advance(parser);
		status = module_result(parser, &result);
		if (status != 0)
			return status;
	}

	/* The body, whose attributes the block reads. */
	status = wgsl_parse_block(parser, &body);
	if (status != 0)
		return status;

	/* The function covers its attributes and its body. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_FUNCTION;
	node.token = name;
	node.first = start;
	node.last = parser->position - 1U;
	node.attributes = attributes;
	node.a = parameters.first;
	node.b = result;
	node.c = body;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the function is read. */
	return 0;
}

/* Reads "attributes name : type", a member of a structure or a parameter. */
static int
module_typed_name(
	struct wgsl_parser *parser,
	enum wgsl_node_kind kind,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t start;
	uint32_t attributes;
	uint32_t name;
	uint32_t type;
	int status;

	/* The attributes, the name, the ':' and the type. */
	start = parser->position;
	attributes = 0;
	status = wgsl_parse_attributes(parser, &attributes);
	if (status != 0)
		return status;
	status = module_name(parser, &name);
	if (status != 0)
		return status;
	status = wgsl_parse_expect(parser, WGSL_TOKEN_COLON);
	if (status != 0)
		return status;
	status = wgsl_parse_type(parser, &type);
	if (status != 0)
		return status;

	/* The node covers its attributes and its type. */
	memset(&node, 0, sizeof(node));
	node.kind = (uint16_t)kind;
	node.token = name;
	node.first = start;
	node.last = parser->position - 1U;
	node.attributes = attributes;
	node.a = type;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the name and its type are read. */
	return 0;
}

/* Reads the result of a function, "attributes type", after the "->". */
static int
module_result(
	struct wgsl_parser *parser,
	uint32_t *made)
{
	struct wgsl_node node;
	uint32_t start;
	uint32_t attributes;
	uint32_t name;
	uint32_t type;
	int status;

	/* The attributes of the result, then its type. */
	start = parser->position;
	attributes = 0;
	status = wgsl_parse_attributes(parser, &attributes);
	if (status != 0)
		return status;
	name = parser->position;
	status = wgsl_parse_type(parser, &type);
	if (status != 0)
		return status;

	/* The result covers its attributes and its type. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_RESULT;
	node.token = name;
	node.first = start;
	node.last = parser->position - 1U;
	node.attributes = attributes;
	node.a = type;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the result is read. */
	return 0;
}

/* Reads one attribute, from its '@'; *seen has a bit for each one read before it. */
static int
module_attribute(
	struct wgsl_parser *parser,
	uint32_t *seen,
	uint32_t *made)
{
	struct wgsl_node node;
	struct wgsl_list arguments;
	enum wgsl_attribute attribute;
	uint32_t start;
	uint32_t name;
	uint32_t bit;
	int status;

	/* Passes the '@' and the name. */
	start = parser->position;
	wgsl_parse_advance(parser);
	name = parser->position;
	status = module_attribute_name(parser, &attribute);
	if (status != 0)
		return status;

	/* Only diagnostic may stand twice on one thing. */
	bit = 1U << (uint32_t)attribute;
	if (attribute != WGSL_ATTRIBUTE_DIAGNOSTIC && (*seen & bit) != 0U) {
		status = wgsl_parse_refuse(parser, name, "the attribute is repeated");
		return status;
	}
	*seen |= bit;

	/* The arguments it takes. */
	status = module_attribute_arguments(parser, &module_attributes[attribute], name, &arguments);
	if (status != 0)
		return status;

	/* The attribute runs from the '@' to its last token. */
	memset(&node, 0, sizeof(node));
	node.kind = WGSL_NODE_ATTRIBUTE;
	node.detail = (uint16_t)attribute;
	node.token = name;
	node.first = start;
	node.last = parser->position - 1U;
	node.a = arguments.first;
	status = wgsl_parse_node(parser, &node, made);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is read. */
	return 0;
}

/* Passes the name of an attribute and tells which it is. */
static int
module_attribute_name(
	struct wgsl_parser *parser,
	enum wgsl_attribute *attribute)
{
	const struct wgsl_token *token;
	enum wgsl_token_kind kind;
	uint32_t index;
	size_t length;
	int order;
	int status;

	/* "const" and "diagnostic" are keywords, so they come as their own kinds. */
	kind = wgsl_parse_peek(parser);
	if (kind == WGSL_TOKEN_CONST) {
		*attribute = WGSL_ATTRIBUTE_CONST;
		wgsl_parse_advance(parser);
		return 0;
	}
	if (kind == WGSL_TOKEN_DIAGNOSTIC) {
		*attribute = WGSL_ATTRIBUTE_DIAGNOSTIC;
		wgsl_parse_advance(parser);
		return 0;
	}
	if (kind != WGSL_TOKEN_IDENTIFIER) {
		status = wgsl_parse_unexpected(parser, "a name");
		return status;
	}

	/* Finds the name among the attributes there are. */
	token = &parser->tokens[parser->position];
	for (index = 0; index < (uint32_t)WGSL_ATTRIBUTE_COUNT; index++) {
		length = strlen(module_attributes[index].name);
		if (length != token->length)
			continue;
		order = memcmp(parser->source + token->offset, module_attributes[index].name, length);
		if (order != 0)
			continue;

		/* Passes the name found. */
		*attribute = (enum wgsl_attribute)index;
		wgsl_parse_advance(parser);
		return 0;
	}

	/* None of them is this. */
	status = wgsl_parse_refuse(parser, parser->position, "unknown attribute");
	return status;
}

/* Reads the parentheses and arguments of an attribute, as its form says. */
static int
module_attribute_arguments(
	struct wgsl_parser *parser,
	const struct module_attribute_form *form,
	uint32_t name,
	struct wgsl_list *arguments)
{
	enum wgsl_token_kind kind;
	enum wgsl_token_kind next;
	int status;

	/* Nothing is read yet. */
	memset(arguments, 0, sizeof(*arguments));

	/* An attribute without arguments has no parentheses at all. */
	kind = wgsl_parse_peek(parser);
	if (form->arguments == MODULE_ARGUMENTS_NONE) {
		if (kind == WGSL_TOKEN_PARENTHESIS_LEFT) {
			status = module_attribute_count(parser, form, name);
			return status;
		}
		return 0;
	}
	if (kind != WGSL_TOKEN_PARENTHESIS_LEFT) {
		status = module_attribute_count(parser, form, name);
		return status;
	}

	/* A diagnostic reads its parentheses itself; empty ones are a matter of number. */
	if (form->arguments == MODULE_ARGUMENTS_CONTROL) {
		next = parser->tokens[parser->position + 1U].kind;
		if (next == WGSL_TOKEN_PARENTHESIS_RIGHT) {
			status = module_attribute_count(parser, form, name);
			return status;
		}
		status = wgsl_parse_diagnostic(parser, arguments);
		return status;
	}

	/* The others are a list up to the ')'. */
	wgsl_parse_advance(parser);
	if (form->arguments == MODULE_ARGUMENTS_EXPRESSIONS)
		status = wgsl_parse_list(parser, WGSL_TOKEN_PARENTHESIS_RIGHT, arguments);
	else
		status = module_attribute_words(parser, arguments);
	if (status != 0)
		return status;

	/* The number of values is the attribute's own. */
	if (arguments->count < form->minimum || arguments->count > form->maximum) {
		status = module_attribute_count(parser, form, name);
		return status;
	}

	/* Succeeded: the arguments are read. */
	return 0;
}

/* Reads names separated by commas up to the ')', which is passed. */
static int
module_attribute_words(
	struct wgsl_parser *parser,
	struct wgsl_list *words)
{
	enum wgsl_token_kind kind;
	uint32_t word;
	int status;

	/* A ',' may follow the last name. */
	for (;;) {
		kind = wgsl_parse_peek(parser);
		if (kind == WGSL_TOKEN_PARENTHESIS_RIGHT)
			break;

		/* Reads one name and adds it. */
		status = wgsl_parse_word(parser, &word);
		if (status != 0)
			return status;
		wgsl_parse_append(parser, words, word);

		/* Without a comma the list ends here. */
		kind = wgsl_parse_peek(parser);
		if (kind != WGSL_TOKEN_COMMA)
			break;
		wgsl_parse_advance(parser);
	}
	status = wgsl_parse_expect(parser, WGSL_TOKEN_PARENTHESIS_RIGHT);
	if (status != 0)
		return status;

	/* Succeeded: the names are read. */
	return 0;
}

/* Refuses an attribute given the wrong number of values, at its name. */
static int
module_attribute_count(
	struct wgsl_parser *parser,
	const struct module_attribute_form *form,
	uint32_t name)
{
	char text[WGSL_ERROR_TEXT];
	int status;

	/* The text names the number the attribute takes. */
	if (form->maximum == 0U)
		snprintf(text, sizeof(text), "the attribute takes no value(s)");
	else if (form->minimum == form->maximum)
		snprintf(text, sizeof(text), "the attribute takes %u value(s)", (unsigned)form->minimum);
	else
		snprintf(text, sizeof(text), "the attribute takes %u to %u value(s)", (unsigned)form->minimum, (unsigned)form->maximum);
	status = wgsl_parse_refuse(parser, name, text);
	return status;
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
