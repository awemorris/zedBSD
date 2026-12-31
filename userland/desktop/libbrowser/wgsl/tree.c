/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The syntax tree of a WGSL shader: reading one from a source, freeing it,
 * giving the text of a token and the error of a node to a later stage, and
 * making the nodes while the parser reads.
 *
 * A node is made after everything below it, so a node's number is greater
 * than those of its operands, and its height is known from theirs.
 */

#include "wgsl/parse.h"
#include "wgsl/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int tree_parse(struct wgsl_module *module, struct wgsl_error *error);
static uint32_t tree_height(const struct wgsl_parser *parser, uint32_t list, uint32_t height);

/*
 * Reads a source into its syntax tree.
 *
 * Gives 0 and a module to be freed with wgsl_module_free; EINVAL with the
 * place and the text of what is wrong in *error; or ENOMEM.  On a failure
 * *module is left alone.  The module keeps its own copy of the source.
 */
int
wgsl_module_read(
	const char *source,
	size_t length,
	struct wgsl_module **module,
	struct wgsl_error *error)
{
	struct wgsl_module *made;
	struct wgsl_token *tokens;
	uint32_t count;
	int status;

	/* Reads the tokens; a source longer than any shader may be, or with no tokens, stops here. */
	status = wgsl_tokens_read(source, length, &tokens, &count, error);
	if (status != 0)
		return status;

	/* Makes the module that owns the tokens, the copy of the source and the tree. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL) {
		free(tokens);
		return ENOMEM;
	}

	/* Hands the tokens over to it. */
	made->tokens = tokens;
	made->token_count = count;

	/* Keeps a copy of the source, since a later stage runs after the page's string is gone. */
	made->source = malloc(length + 1U);
	if (made->source == NULL) {
		wgsl_module_free(made);
		return ENOMEM;
	}

	/* The byte after the source ends it for whoever prints it. */
	if (length > 0)
		memcpy(made->source, source, length);
	made->source[length] = '\0';
	made->length = length;

	/* Reads the tokens into the tree. */
	status = tree_parse(made, error);
	if (status != 0) {
		wgsl_module_free(made);
		return status;
	}

	*module = made;

	/* Succeeded: the caller owns the module. */
	return 0;
}

/*
 * Frees a module and all it holds; NULL is nothing.
 */
void
wgsl_module_free(
	struct wgsl_module *module)
{
	/* Nothing was read. */
	if (module == NULL)
		return;

	/* The nodes, the tokens and the copy of the source go with the module. */
	free(module->nodes);
	free(module->tokens);
	free(module->source);
	free(module);
}

/*
 * Finds the text of a token in the module's copy of the source.
 *
 * *length is set to the number of bytes; no NUL ends them.
 */
const char *
wgsl_module_text(
	const struct wgsl_module *module,
	uint32_t token,
	size_t *length)
{
	const struct wgsl_token *found;

	found = &module->tokens[token];
	*length = found->length;

	/* Succeeded: the first byte of the token. */
	return module->source + found->offset;
}

/*
 * Records an error about the bytes a node covers.
 *
 * Every error of a later stage is told through this, so that a page sees the
 * same kind of place as for a parse error.
 */
void
wgsl_module_error(
	const struct wgsl_module *module,
	uint32_t node,
	const char *text,
	struct wgsl_error *error)
{
	const struct wgsl_token *first;
	const struct wgsl_token *last;

	/* From the first byte of the first token to the end of the last one. */
	first = &module->tokens[module->nodes[node].first];
	last = &module->tokens[module->nodes[node].last];
	wgsl_error_set(error, first->offset, last->offset + last->length - first->offset, text);
}

/*
 * Adds a node whose lists and operands are already in the array.
 *
 * The height is computed here and next is cleared, so a caller fills in the
 * other members only.  *made is the new node's number.  Gives EINVAL with the
 * error at the node's token when the tree has too many nodes or an expression
 * is too high, or ENOMEM.
 */
int
wgsl_parse_node(
	struct wgsl_parser *parser,
	const struct wgsl_node *node,
	uint32_t *made)
{
	const struct wgsl_token *token;
	struct wgsl_node copy;
	uint32_t height;
	int status;

	/* Refuses a tree of more nodes than any shader may have; the NONE at 0 is not counted. */
	token = &parser->tokens[node->token];
	if (parser->nodes.count > WGSL_MAX_NODES) {
		wgsl_error_set(parser->error, token->offset, token->length, "the shader has more than 524288 syntax nodes");
		return EINVAL;
	}

	/* Finds the highest node below this one; each node is below one other, so this takes time in proportion to the nodes. */
	height = tree_height(parser, node->attributes, 0U);
	height = tree_height(parser, node->a, height);
	height = tree_height(parser, node->b, height);
	height = tree_height(parser, node->c, height);
	height = tree_height(parser, node->d, height);

	copy = *node;
	copy.height = height + 1U;
	copy.next = 0;

	/* Refuses an expression too high for a later stage to walk. */
	if (copy.kind >= WGSL_NODE_LITERAL && copy.height > WGSL_MAX_HEIGHT) {
		wgsl_error_set(parser->error, token->offset, token->length, "the expression has more than 512 steps in a row");
		return EINVAL;
	}

	/* Publishes the node at the end of the array. */
	status = wb_vector_push(&parser->nodes, &copy);
	if (status != 0)
		return status;

	*made = (uint32_t)(parser->nodes.count - 1U);

	/* Succeeded: the node has its number. */
	return 0;
}

/*
 * Adds a node, not yet in any list, to the end of a list.
 */
void
wgsl_parse_append(
	struct wgsl_parser *parser,
	struct wgsl_list *list,
	uint32_t node)
{
	struct wgsl_node *last;

	/* The first node begins the list; a later one is the next of the last. */
	if (list->first == 0) {
		list->first = node;
	} else {
		last = wb_vector_at(&parser->nodes, list->last);
		last->next = node;
	}
	list->last = node;
	list->count++;
}

/* Reads the module's tokens into an array of nodes that the module takes. */
static int
tree_parse(
	struct wgsl_module *module,
	struct wgsl_error *error)
{
	struct wgsl_parser parser;
	struct wgsl_node none;
	uint32_t root;
	int status;

	/* Starts at the first token. */
	parser.source = module->source;
	parser.tokens = module->tokens;
	parser.position = 0;
	parser.half = 0;
	parser.nesting = 0;
	parser.blocks = 0;
	parser.error = error;
	wb_vector_init(&parser.nodes, sizeof(struct wgsl_node));

	/* Node 0 names nothing. */
	memset(&none, 0, sizeof(none));
	status = wb_vector_push(&parser.nodes, &none);
	if (status != 0)
		return status;

	/* Reads the whole module. */
	status = wgsl_parse_module(&parser, &root);
	if (status != 0) {
		wb_vector_release(&parser.nodes);
		return status;
	}

	/* The module takes the array itself. */
	module->nodes = parser.nodes.items;
	module->node_count = (uint32_t)parser.nodes.count;
	module->root = root;

	/* Succeeded: the tree belongs to the module. */
	return 0;
}

/* The greatest height of the nodes of a list, not less than the one given. */
static uint32_t
tree_height(
	const struct wgsl_parser *parser,
	uint32_t list,
	uint32_t height)
{
	const struct wgsl_node *node;
	uint32_t index;

	/* Takes each node of the list in turn. */
	for (index = list; index != 0; index = node->next) {
		node = wb_vector_at(&parser->nodes, index);
		if (node->height > height)
			height = node->height;
	}

	/* Succeeded: the greatest one. */
	return height;
}
