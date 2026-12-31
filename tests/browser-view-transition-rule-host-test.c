/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks which @view-transition rule applies to a document (CSS View
 * Transitions Level 2): the last in cascade order, the unlayered one over the
 * layered ones and a later layer over an earlier one, among the rules whose
 * media apply; its types are its own, and navigation: none asks for none.
 */

#include "css/css.h"
#include "vm/vm.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;

/* A case: its name, its sheets (the second may be NULL), the viewport's width, and whether a transition is asked and with which types. */
struct rule_case {
	const char *name;
	const char *first;
	const char *second;
	float width;
	int wanted;
	const char *types;
};

static const struct rule_case cases[] = {
	{ "no rule", "a { color: red; }", NULL, 800.0f, 0, "" },
	{ "auto with types", "@view-transition { navigation: auto; types: a b; }", NULL, 800.0f, 1, "a b" },
	{ "later sheet wins", "@view-transition { navigation: auto; }", "@view-transition { navigation: none; }", 800.0f, 0, "" },
	{ "unlayered over layered", "@view-transition { navigation: auto; types: u; } @layer x { @view-transition { navigation: none; } }", NULL, 800.0f, 1, "u" },
	{ "unlayered after layered", "@layer x { @view-transition { navigation: none; } } @view-transition { navigation: auto; }", NULL, 800.0f, 1, "" },
	{ "later layer wins", "@layer a, b; @layer b { @view-transition { navigation: auto; types: b; } } @layer a { @view-transition { navigation: none; } }", NULL, 800.0f, 1, "b" },
	{ "media applies", "@view-transition { navigation: none; } @media (min-width: 500px) { @view-transition { navigation: auto; types: wide; } }", NULL, 800.0f, 1, "wide" },
	{ "media does not apply", "@view-transition { navigation: none; } @media (min-width: 500px) { @view-transition { navigation: auto; } }", NULL, 300.0f, 0, "" },
	{ "types of the winner alone", "@view-transition { navigation: auto; types: a; } @view-transition { navigation: auto; }", NULL, 800.0f, 1, "" },
	{ "no navigation given", "@view-transition { types: a; }", NULL, 800.0f, 0, "" }
};

/* Adds a sheet of ASCII text to the engine. */
static int
add_sheet(
	struct css_engine *engine,
	const char *text)
{
	static uint16_t units[1024];
	size_t length;
	size_t index;

	length = strlen(text);
	if (length > sizeof(units) / sizeof(units[0]))
		return 1;
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)text[index];
	return css_engine_add_sheet(engine, units, length);
}

/* Runs one case in an engine of its own. */
static void
run_case(
	struct vm_heap *heap,
	const struct rule_case *wanted)
{
	struct css_engine *engine;
	struct vm_string *types[8];
	char text[256];
	size_t count;
	size_t index;
	size_t at;
	size_t unit;
	int error;
	int asked;

	engine = NULL;
	error = css_engine_create(&engine, heap);
	if (error != 0) {
		printf("FAIL %s: no engine\n", wanted->name);
		failures++;
		return;
	}
	css_engine_set_viewport(engine, wanted->width, 600.0f);
	error = add_sheet(engine, wanted->first);
	if (error == 0 && wanted->second != NULL)
		error = add_sheet(engine, wanted->second);
	if (error != 0) {
		printf("FAIL %s: no sheet\n", wanted->name);
		failures++;
		css_engine_destroy(engine);
		return;
	}

	/* What applies, its types written with a space between. */
	count = 0;
	asked = css_engine_navigation_transition(engine, types, 8U, &count);
	at = 0;
	for (index = 0; index < count && index < 8U; index++) {
		if (index != 0)
			text[at++] = ' ';
		for (unit = 0; unit < types[index]->length && at + 2U < sizeof(text); unit++)
			text[at++] = (char)vm_string_at(types[index], unit);
	}
	text[at] = '\0';
	if (asked != wanted->wanted || strcmp(text, wanted->types) != 0) {
		printf("FAIL %s: %d [%s], not %d [%s]\n", wanted->name, asked, text, wanted->wanted, wanted->types);
		failures++;
	} else {
		printf("PASS %s\n", wanted->name);
	}
	css_engine_destroy(engine);
}

int
main(
	void)
{
	struct vm_heap *heap;
	size_t index;
	int error;

	heap = NULL;
	error = vm_heap_create(&heap, (size_t)64U * 1024U * 1024U);
	if (error != 0) {
		printf("FAIL heap\n");
		return 1;
	}
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		run_case(heap, &cases[index]);
	vm_heap_destroy(heap);
	return failures != 0;
}
