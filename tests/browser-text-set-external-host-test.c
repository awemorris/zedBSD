/*
 * Checks that a text whose characters are set anew as a whole tells the heap
 * of its buffer's room, so that the bytes a collection takes back are those
 * it was told of (the heap asserts that they are).
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "dom/dom.h"
#include "vm/vm.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* The characters of a long text, and how many texts are made. */
#define TEXT_LONG	100000U
#define TEXT_COUNT	64U

static int make_texts(struct dom_document *document, const uint16_t *units);

/* Makes texts, sets each from short to long, drops them and collects. */
int
main(
	void)
{
	struct vm_heap *heap;
	struct dom_document *document;
	uint16_t *units;
	size_t index;
	int error;

	/* A heap with a document. */
	error = vm_heap_create(&heap, 0);
	if (error != 0)
		return 2;
	vm_heap_set_stack_base(heap, __builtin_frame_address(0));
	document = dom_document_create(heap);
	units = malloc(TEXT_LONG * sizeof(uint16_t));
	if (document == NULL || units == NULL)
		return 2;
	for (index = 0; index < TEXT_LONG; index++)
		units[index] = (uint16_t)'x';

	/* The texts, made in a function of their own so that none is left on this stack. */
	error = make_texts(document, units);
	if (error != 0)
		return 2;
	vm_heap_collect(heap);
	vm_heap_collect(heap);

	/* The end of the heap frees the rest. */
	free(units);
	vm_heap_destroy(heap);
	printf("browser-text-set-external: ok\n");
	return 0;
}

/* Makes texts of no characters and sets each to the long ones, then to a few. */
static __attribute__((noinline)) int
make_texts(
	struct dom_document *document,
	const uint16_t *units)
{
	struct dom_node *node;
	unsigned made;
	int error;

	/* Half keep the long characters, which are more than they were made with. */
	for (made = 0; made < TEXT_COUNT; made++) {
		node = dom_text_create(document, units, 1);
		if (node == NULL)
			return 1;
		error = dom_text_set(node, units, TEXT_LONG);
		if (error != 0)
			return error;
		if ((made & 1U) != 0U) {
			error = dom_text_set(node, units, 2);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: no text is reached any more. */
	return 0;
}
