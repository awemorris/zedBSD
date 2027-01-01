/*
 * Verifies that bottom-up disconnected DOM tree assembly performs O(N) work
 * (not O(N^2) subtree walks) in dom_select_tree_changed and dom_slots_inserted.
 * Compiled alongside dom/select.c and dom/shadow.c with -finstrument-functions
 * so the check measures deterministic function-call counts rather than wall time.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "dom/dom.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_instrument_calls;
static int g_instrument_active;

__attribute__((no_instrument_function))
void
__cyg_profile_func_enter(
	void *this_fn,
	void *call_site)
{
	(void)this_fn;
	(void)call_site;
	if (g_instrument_active)
		g_instrument_calls++;
}

__attribute__((no_instrument_function))
void
__cyg_profile_func_exit(
	void *this_fn,
	void *call_site)
{
	(void)this_fn;
	(void)call_site;
}

/* Minimal stubs for symbols referenced by dom/select.c and dom/shadow.c. */
__attribute__((no_instrument_function))
int
dom_element_is(
	const struct dom_node *node,
	int ns,
	int tag)
{
	const struct dom_element *element;

	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	return element->ns == (uint16_t)ns && element->tag == (uint16_t)tag;
}

__attribute__((no_instrument_function))
struct vm_string *
dom_attribute_ascii(
	const struct dom_element *element,
	const char *name)
{
	(void)element;
	(void)name;
	return NULL;
}

__attribute__((no_instrument_function))
void
dom_note_change(
	struct dom_node *node,
	enum dom_change_kind kind,
	struct dom_node *child,
	const struct vm_string *attribute)
{
	(void)node;
	(void)kind;
	(void)child;
	(void)attribute;
}

__attribute__((no_instrument_function))
struct dom_shadow_root *
dom_shadow_of(
	const struct dom_node *node)
{
	(void)node;
	return NULL;
}

__attribute__((no_instrument_function))
const char *
dom_tag_name(
	int tag)
{
	(void)tag;
	return "";
}

__attribute__((no_instrument_function))
uint16_t
vm_string_at(
	const struct vm_string *string,
	size_t index)
{
	(void)string;
	(void)index;
	return 0;
}

__attribute__((no_instrument_function))
void
vm_heap_barrier_card(
	struct vm_heap *heap,
	struct vm_cell *owner)
{
	(void)heap;
	(void)owner;
}

__attribute__((no_instrument_function))
void
vm_heap_mark_reached(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	(void)heap;
	(void)cell;
}

__attribute__((no_instrument_function))
struct dom_node *
dom_tree_root(
	const struct dom_node *node)
{
	while (node != NULL && node->parent != NULL)
		node = node->parent;
	return (struct dom_node *)node;
}

/* The trees of this test have no root kept, so each look walks up as dom_tree_root does. */
__attribute__((no_instrument_function))
struct dom_node *
dom_tree_root_changing(
	const struct dom_node *node)
{
	return dom_tree_root(node);
}

/* No tree of this test is a shadow tree. */
__attribute__((no_instrument_function))
struct dom_element *
dom_shadow_host(
	const struct dom_node *node)
{
	(void)node;
	return NULL;
}

/* No document of this test has a table of ids: the caller walks the tree itself. */
__attribute__((no_instrument_function))
int
dom_lookup_id_below(
	const struct dom_node *root,
	const struct vm_string *value,
	size_t start,
	size_t end,
	struct dom_element **first,
	int *several)
{
	(void)root;
	(void)value;
	(void)start;
	(void)end;
	*first = NULL;
	*several = 0;
	return 0;
}

__attribute__((no_instrument_function))
int
dom_element_can_attach_shadow(
	const struct dom_element *element)
{
	(void)element;
	return 0;
}

__attribute__((no_instrument_function))
int
dom_option_text(
	const struct dom_element *option,
	struct wb_units *out)
{
	(void)option;
	(void)out;
	return 0;
}

__attribute__((no_instrument_function))
void *
vm_heap_alloc(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	size_t size)
{
	(void)heap;
	(void)type;
	return calloc(1, size);
}

__attribute__((no_instrument_function))
void
vm_heap_trace_cell(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	(void)heap;
	(void)slot;
}

__attribute__((no_instrument_function))
int
vm_string_equal(
	const struct vm_string *a,
	const struct vm_string *b)
{
	return a == b;
}

__attribute__((no_instrument_function))
int
vm_string_equal_ascii(
	const struct vm_string *s,
	const char *ascii)
{
	(void)s;
	(void)ascii;
	return 0;
}

__attribute__((no_instrument_function))
int
wb_string_parse_integer(
	const uint16_t *units,
	size_t length,
	int64_t *out)
{
	(void)units;
	(void)length;
	(void)out;
	return 0;
}

__attribute__((no_instrument_function))
void
wb_units_init(
	struct wb_units *units)
{
	memset(units, 0, sizeof(*units));
}

__attribute__((no_instrument_function))
void
wb_units_release(
	struct wb_units *units)
{
	(void)units;
}

__attribute__((no_instrument_function))
void
dom_node_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	(void)heap;
	(void)cell;
}

__attribute__((no_instrument_function))
int
dom_node_finalize(
	struct vm_cell *cell)
{
	(void)cell;
	return 0;
}

__attribute__((no_instrument_function))
uint64_t
dom_sheets_stamp_new(
	void)
{
	return 1ULL;
}

__attribute__((no_instrument_function))
static uint64_t
measure_bottom_up(
	size_t depth,
	int include_option_leaf)
{
	struct dom_document doc;
	struct dom_element *nodes;
	size_t i;
	uint64_t calls;

	memset(&doc, 0, sizeof(doc));
	doc.node.type = DOM_DOCUMENT;
	doc.node.document = &doc;
	nodes = calloc(depth, sizeof(*nodes));
	if (nodes == NULL) {
		fprintf(stderr, "OOM\n");
		exit(1);
	}
	for (i = 0; i < depth; i++) {
		nodes[i].node.type = DOM_ELEMENT;
		nodes[i].node.document = &doc;
		nodes[i].ns = DOM_NS_HTML;
		nodes[i].tag = (i == 0 && include_option_leaf) ? DOM_TAG_OPTION : DOM_TAG_DIV;
#ifdef DOM_NODE_HAS_OPTION
		if (nodes[i].tag == DOM_TAG_OPTION)
			nodes[i].node.flags |= DOM_NODE_HAS_OPTION;
#endif
	}

	g_instrument_calls = 0;
	g_instrument_active = 1;
	for (i = 1; i < depth; i++) {
		nodes[i - 1].node.parent = &nodes[i].node;
		nodes[i].node.first_child = &nodes[i - 1].node;
		nodes[i].node.last_child = &nodes[i - 1].node;
#ifdef DOM_NODE_HAS_OPTION
		nodes[i].node.flags |= (nodes[i - 1].node.flags & DOM_NODE_HAS_OPTION);
#endif
		dom_select_tree_changed(&nodes[i - 1].node);
		dom_slots_inserted(&nodes[i].node, &nodes[i - 1].node);
	}
	g_instrument_active = 0;
	calls = g_instrument_calls;
	free(nodes);
	return calls;
}

__attribute__((no_instrument_function))
int
main(
	void)
{
	uint64_t c1;
	uint64_t c2;
	uint64_t opt1;
	uint64_t opt2;
	int failed;

	failed = 0;
	c1 = measure_bottom_up(500, 0);
	c2 = measure_bottom_up(1000, 0);
	printf("plain: n=500 calls=%llu n=1000 calls=%llu\n",
	       (unsigned long long)c1, (unsigned long long)c2);
	if (c2 > 20000ULL || (c1 > 0ULL && c2 > c1 * 3ULL)) {
		printf("FAIL plain: super-linear scaling\n");
		failed = 1;
	} else {
		printf("PASS plain\n");
	}

	opt1 = measure_bottom_up(500, 1);
	opt2 = measure_bottom_up(1000, 1);
	printf("with-option-leaf: n=500 calls=%llu n=1000 calls=%llu\n",
	       (unsigned long long)opt1, (unsigned long long)opt2);
	if (opt2 > 20000ULL || (opt1 > 0ULL && opt2 > opt1 * 3ULL)) {
		printf("FAIL with-option-leaf: super-linear scaling\n");
		failed = 1;
	} else {
		printf("PASS with-option-leaf\n");
	}

	printf("browser-disconnected-append-scaling-host-test: %s\n", failed ? "FAIL" : "PASS");
	return failed ? 1 : 0;
}
