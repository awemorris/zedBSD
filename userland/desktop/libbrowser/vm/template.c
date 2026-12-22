/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Templates of the browser's own code.
 *
 * The browser compiles its own source text (the prelude and the like) once
 * for each heap.  A template is the compiled code of one such source, made
 * from the first heap's result and kept for the life of the process, so a
 * new heap builds the same code units from it without parsing or compiling
 * the source again.
 *
 * A template holds no cell of any heap: its constants are numbers, and
 * indexes of the template's own strings, BigInts and code units.  Instantiating it makes new
 * cells in the heap, which share the template's words, handlers and source
 * positions (the code of a code unit never changes), and interns the atoms
 * again so that a shape's keys compare by pointer inside that heap.
 *
 * A published template is read-only, and is never freed while the process
 * runs, so a reader needs no reference count.
 */

#include "vm/bytecode.h"
#include "vm/internal.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many templates a process keeps (one for each source of the browser's own code that is kept). */
#define VM_TEMPLATE_MAX		16U

/* The number a name has when the code unit has none. */
#define TEMPLATE_NONE		UINT32_MAX

/* How many entries the table that numbers the cells starts with (a power of two). */
#define TEMPLATE_MAP_START	1024U

/* How many entries the lists of a template grow by. */
#define TEMPLATE_GROW		1024U

/* What a constant of a template stands for. */
enum {
	TEMPLATE_VALUE,
	TEMPLATE_STRING,
	TEMPLATE_CODE,
	TEMPLATE_BIGINT
};

/*
 * One constant of a template's code unit.
 *
 * A value that is not a cell is kept as it is; a string, a BigInt and a code
 * unit are kept as the number of the template's own string, BigInt or code
 * unit, since the cell of a heap cannot be shared.
 */
struct template_constant {
	uint32_t kind;
	uint32_t index;
	vm_value bits;
};

/*
 * One string of a template: its UTF-16 units in the template's pool, and
 * whether a heap must intern it as an atom.
 */
struct template_string {
	uint32_t offset;
	uint32_t length;
	uint32_t atom;
};

/*
 * One BigInt of a template: its limbs in the template's pool, least
 * significant first, and its sign.
 */
struct template_bigint {
	uint32_t offset;
	uint32_t length;
	uint32_t negative;
};

/*
 * One code unit of a template.
 *
 * The words, the handlers and the positions are the arrays of the code unit
 * the template was made from, which the heap that made it no longer frees.
 */
struct template_code {
	const uint32_t *words;
	const struct vm_handler *handlers;
	const struct vm_position *positions;
	struct template_constant *constants;
	uint32_t word_count;
	uint32_t register_count;
	uint32_t parameter_count;
	uint32_t constant_count;
	uint32_t handler_count;
	uint32_t position_count;
	uint32_t flags;
	uint32_t arguments_register;
	uint32_t length;
	uint32_t name;
};

/*
 * The compiled code of one source, in a form no heap owns.
 *
 * codes[0] is the program; a code unit made inside another comes after it.
 */
struct vm_template {
	const void *key;
	uint32_t code_count;
	struct template_code *codes;
	uint32_t string_count;
	struct template_string *strings;
	uint16_t *units;
	uint32_t bigint_count;
	struct template_bigint *bigints;
	uint32_t *limbs;
};

/*
 * The cells a heap has made for the strings and the BigInts of a template,
 * by their numbers (string_count and bigint_count of them), so that a cell
 * the template holds twice is one cell of the heap.  The arrays keep the
 * cells' addresses while later cells are made, so a tracer marks them by
 * value (no collection moves them meanwhile).
 */
struct template_memo {
	struct vm_string **strings;
	struct vm_bigint **bigints;
	uint32_t string_count;
	uint32_t bigint_count;
};

/*
 * A table from a cell's address to its number in the template.
 *
 * It is open addressing; an empty entry has a NULL key.
 */
struct template_map {
	const void **keys;
	uint32_t *values;
	uint32_t capacity;
	uint32_t count;
};

/*
 * The state of building one template from the code of a heap.
 *
 * It lives only inside vm_template_publish.
 */
struct template_builder {
	struct vm_template *template;
	struct vm_code **list;
	uint32_t list_count;
	uint32_t list_capacity;
	uint32_t string_capacity;
	uint32_t bigint_capacity;
	size_t limb_count;
	size_t limb_capacity;
	struct template_map codes;
	struct template_map strings;
	struct template_map bigints;
	uint32_t *limbs;
	struct wb_units units;
};

/*
 * The templates of the process.
 *
 * A slot is empty (NULL) until a template is published into it, and then
 * never changes.  Slots fill from the first, so a reader stops at the first
 * empty one.  Readers and writers use the atomic operations only.
 */
static struct vm_template *template_slots[VM_TEMPLATE_MAX];

/*
 * The units an empty string is made from, so that no pointer into the pool
 * is formed for a string that has none (a template of empty strings has no
 * pool).  It is never written.
 */
static const uint16_t template_no_units[1] = { 0 };

static uint32_t template_hash(const void *pointer, uint32_t capacity);
static int template_map_grow(struct template_map *map);
static int template_map_put(struct template_map *map, const void *key, uint32_t value, uint32_t *found);
static uint32_t template_map_get(const struct template_map *map, const void *key);
static void template_map_release(struct template_map *map);
static void template_builder_release(struct template_builder *builder);
static int template_build(struct template_builder *builder, struct vm_code *root);
static int template_collect(struct template_builder *builder, struct vm_code *root);
static int template_list_add(struct template_builder *builder, struct vm_code *code);
static int template_string_index(struct template_builder *builder, const struct vm_string *string, uint32_t *index);
static int template_bigint_index(struct template_builder *builder, const struct vm_bigint *big, uint32_t *index);
static int template_fill_code(struct template_builder *builder, uint32_t index);
static void template_mark(const struct template_builder *builder, int shared);
static void template_free(struct vm_template *template);
static struct vm_code *template_code_cell(struct vm_heap *heap, const struct template_code *source);
static struct vm_string *template_string_cell(struct vm_heap *heap, const struct vm_template *template, struct template_memo *memo, uint32_t index);
static struct vm_bigint *template_bigint_cell(struct vm_heap *heap, const struct vm_template *template, struct template_memo *memo, uint32_t index);
static int template_fill_cell(struct vm_heap *heap, const struct vm_template *template, struct vm_code **made, struct template_memo *memo, uint32_t index);
static void template_memo_trace(struct vm_heap *heap, void *context);

/*
 * Finds the template published under a key.
 *
 * Returns NULL when there is none.  The template is read-only and lives as
 * long as the process.
 */
const struct vm_template *
vm_template_find(
	const void *key)
{
	struct vm_template *template;
	unsigned slot;

	/* Looks through the filled slots, which are a prefix of the table. */
	for (slot = 0; slot < VM_TEMPLATE_MAX; slot++) {
		template = portable_atomic_load(&template_slots[slot], PORTABLE_ACQUIRE);
		if (template == NULL)
			return NULL;
		if (template->key == key)
			return template;
	}

	/* The table is full and none has the key. */
	return NULL;
}

/*
 * Makes a template from a heap's compiled code and publishes it under a key.
 *
 * The caller is the thread of the heap, right after the code was compiled.
 * On success the code units of the heap become shared: their words,
 * handlers and positions belong to the template and are never freed.
 * Returns EEXIST when a template of the key is published already, ENOTSUP
 * when the code holds what a template cannot (a constant that is neither a
 * number, a string, a BigInt nor a code unit, or a source text), ENOSPC when
 * the table is full, and ENOMEM; the heap's code is as it was then.
 */
int
vm_template_publish(
	const void *key,
	struct vm_code *code)
{
	struct template_builder builder;
	const struct vm_template *found;
	struct vm_template *template;
	struct vm_template *expected;
	unsigned slot;
	int published;
	int error;

	/* Refuses a key that has a template already. */
	found = vm_template_find(key);
	if (found != NULL)
		return EEXIST;

	/* Makes the empty template. */
	template = calloc(1, sizeof(*template));
	if (template == NULL)
		return ENOMEM;
	template->key = key;

	/* Describes the code in the template; the heap is not touched. */
	memset(&builder, 0, sizeof(builder));
	wb_units_init(&builder.units);
	builder.template = template;
	error = template_build(&builder, code);
	if (error != 0) {
		template_builder_release(&builder);
		template_free(template);
		return error;
	}

	/*
	 * Marks the code units as sharing their arrays with the template.
	 * Nothing allocates from the heap between this mark and the
	 * publication, so the heap is neither collected nor destroyed in
	 * between and the arrays stay alive.
	 */
	template_mark(&builder, 1);

	/* Publishes the template into the first empty slot, unless another thread published the key first. */
	published = 0;
	error = ENOSPC;
	for (slot = 0; slot < VM_TEMPLATE_MAX; slot++) {
		expected = NULL;
		published = portable_atomic_compare_exchange(&template_slots[slot], &expected, template, 0, PORTABLE_ACQ_REL, PORTABLE_ACQUIRE);
		if (published) {
			error = 0;
			break;
		}
		if (expected->key == key) {
			error = EEXIST;
			break;
		}
	}

	/* Takes back the mark and the memory of a template that did not get in. */
	if (!published) {
		template_mark(&builder, 0);
		template_builder_release(&builder);
		template_free(template);
		return error;
	}

	/* Succeeded: the template is published and the code units share its arrays. */
	template_builder_release(&builder);
	return 0;
}

/*
 * Makes the code units of a template in a heap.
 *
 * The new code units share the template's words, handlers and positions;
 * their constants and names are new cells of the heap.  *code is the program
 * on success.  Returns ENOMEM when the heap or the memory is full.
 */
int
vm_template_instantiate(
	struct vm_heap *heap,
	const struct vm_template *template,
	struct vm_code **code)
{
	struct vm_code **made;
	struct template_memo memo;
	struct vm_cell *root;
	uint32_t index;
	int error;

	/* The code units, the strings and the BigInts made so far, by their numbers in the template. */
	*code = NULL;
	made = calloc(template->code_count, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	memo.strings = calloc((size_t)template->string_count + 1U, sizeof(*memo.strings));
	if (memo.strings == NULL) {
		free(made);
		return ENOMEM;
	}
	memo.bigints = calloc((size_t)template->bigint_count + 1U, sizeof(*memo.bigints));
	if (memo.bigints == NULL) {
		free(memo.strings);
		free(made);
		return ENOMEM;
	}
	memo.string_count = template->string_count;
	memo.bigint_count = template->bigint_count;

	/* Makes the program's cell, which the heap keeps alive from here until the work is done. */
	made[0] = template_code_cell(heap, &template->codes[0]);
	if (made[0] == NULL) {
		free(memo.strings);
		free(memo.bigints);
		free(made);
		return ENOMEM;
	}
	root = &made[0]->cell;
	error = vm_heap_add_root_fast(heap, &root);
	if (error != 0) {
		free(memo.strings);
		free(memo.bigints);
		free(made);
		return error;
	}
	error = vm_heap_add_tracer_fast(heap, template_memo_trace, &memo);
	if (error != 0) {
		vm_heap_remove_root_fast(heap, &root);
		free(memo.strings);
		free(memo.bigints);
		free(made);
		return error;
	}

	/*
	 * Fills each code unit, in the order of the template, so that a cell
	 * made along the way is stored into an unit that is already reachable
	 * before the heap makes the next one.
	 */
	error = 0;
	for (index = 0; error == 0 && index < template->code_count; index++)
		error = template_fill_cell(heap, template, made, &memo, index);
	vm_heap_remove_tracer_fast(heap, template_memo_trace, &memo);
	vm_heap_remove_root_fast(heap, &root);

	/* Reports a code unit or a string the heap could not make. */
	if (error != 0) {
		free(memo.strings);
		free(memo.bigints);
		free(made);
		return error;
	}

	/* Succeeded: the program, which reaches all the others. */
	*code = made[0];
	free(memo.strings);
	free(memo.bigints);
	free(made);
	return 0;
}

/* Gives an address a place in a table that has a power of two entries. */
static uint32_t
template_hash(
	const void *pointer,
	uint32_t capacity)
{
	uintptr_t address;

	/* Mixes the address, since the low bits of a cell's are always the same. */
	address = (uintptr_t)pointer;
	address ^= address >> 17;
	address *= 0x9E3779B1U;
	return (uint32_t)(address >> 3) & (capacity - 1U);
}

/* Makes the table twice as large and moves the entries into it. */
static int
template_map_grow(
	struct template_map *map)
{
	struct template_map grown;
	uint32_t index;
	uint32_t place;

	/* The larger table. */
	grown.capacity = map->capacity != 0U ? map->capacity * 2U : TEMPLATE_MAP_START;
	grown.count = 0;
	grown.keys = calloc(grown.capacity, sizeof(*grown.keys));
	if (grown.keys == NULL)
		return ENOMEM;
	grown.values = calloc(grown.capacity, sizeof(*grown.values));
	if (grown.values == NULL) {
		free(grown.keys);
		return ENOMEM;
	}

	/* Moves each entry to its place in the larger table. */
	for (index = 0; index < map->capacity; index++) {
		if (map->keys[index] == NULL)
			continue;
		place = template_hash(map->keys[index], grown.capacity);
		while (grown.keys[place] != NULL)
			place = (place + 1U) & (grown.capacity - 1U);
		grown.keys[place] = map->keys[index];
		grown.values[place] = map->values[index];
		grown.count++;
	}

	/* Replaces the table. */
	free(map->keys);
	free(map->values);
	*map = grown;
	return 0;
}

/*
 * Enters a key with a number, or finds the number it already has.
 *
 * Returns 0 when the key is new, EEXIST with its earlier number in *found
 * when it was there, and ENOMEM.
 */
static int
template_map_put(
	struct template_map *map,
	const void *key,
	uint32_t value,
	uint32_t *found)
{
	uint32_t place;
	int error;

	/* Keeps the table at most half full. */
	if ((map->count + 1U) * 2U > map->capacity) {
		error = template_map_grow(map);
		if (error != 0)
			return error;
	}

	/* Looks for the key from its place on. */
	place = template_hash(key, map->capacity);
	while (map->keys[place] != NULL) {
		if (map->keys[place] == key) {
			*found = map->values[place];
			return EEXIST;
		}
		place = (place + 1U) & (map->capacity - 1U);
	}

	/* Enters it into the empty entry. */
	map->keys[place] = key;
	map->values[place] = value;
	map->count++;
	*found = value;
	return 0;
}

/* Finds a key's number in the table, or TEMPLATE_NONE. */
static uint32_t
template_map_get(
	const struct template_map *map,
	const void *key)
{
	uint32_t place;

	/* An empty table has no entry. */
	if (map->capacity == 0U)
		return TEMPLATE_NONE;

	/* Looks for the key from its place on. */
	place = template_hash(key, map->capacity);
	while (map->keys[place] != NULL) {
		if (map->keys[place] == key)
			return map->values[place];
		place = (place + 1U) & (map->capacity - 1U);
	}

	/* The key is not in the table. */
	return TEMPLATE_NONE;
}

/* Frees a table. */
static void
template_map_release(
	struct template_map *map)
{
	free(map->keys);
	free(map->values);
	map->keys = NULL;
	map->values = NULL;
	map->capacity = 0;
	map->count = 0;
}

/* Frees what a builder holds besides the template. */
static void
template_builder_release(
	struct template_builder *builder)
{
	free(builder->list);
	builder->list = NULL;
	free(builder->limbs);
	builder->limbs = NULL;
	template_map_release(&builder->codes);
	template_map_release(&builder->strings);
	template_map_release(&builder->bigints);
	wb_units_release(&builder->units);
}

/* Describes the code units and strings that a program reaches in the builder's template. */
static int
template_build(
	struct template_builder *builder,
	struct vm_code *root)
{
	struct vm_template *template;
	uint32_t index;
	int error;

	/* Finds the code units the program reaches. */
	template = builder->template;
	error = template_collect(builder, root);
	if (error != 0)
		return error;

	/* The table of descriptions. */
	template->codes = calloc(builder->list_count, sizeof(*template->codes));
	if (template->codes == NULL)
		return ENOMEM;
	template->code_count = builder->list_count;

	/* Describes each code unit. */
	for (index = 0; index < builder->list_count; index++) {
		error = template_fill_code(builder, index);
		if (error != 0)
			return error;
	}

	/* The template now owns the pools of units and of limbs, which the builder keeps no more. */
	template->limbs = builder->limbs;
	builder->limbs = NULL;
	template->units = builder->units.data;
	builder->units.data = NULL;
	builder->units.length = 0;
	builder->units.capacity = 0;
	return 0;
}

/*
 * Lists the code units a program reaches, the program first and each unit
 * after the one that holds it.
 *
 * Returns ENOTSUP for a code unit that keeps its source text, or a constant
 * that is not a number, a string, a BigInt or a code unit.
 */
static int
template_collect(
	struct template_builder *builder,
	struct vm_code *root)
{
	struct vm_code *code;
	struct vm_cell *cell;
	uint32_t index;
	uint32_t constant;
	uint32_t found;
	int is_cell;
	int error;

	/* The program is the first. */
	error = template_list_add(builder, root);
	if (error != 0)
		return error;

	/* Goes through the list, which grows as the units' constants name more code units. */
	for (index = 0; index < builder->list_count; index++) {
		code = builder->list[index];

		/* The browser's own code is compiled with no source text. */
		if (code->source != NULL)
			return ENOTSUP;

		/* A stub is a function of a page's script, which has source text; refused all the same. */
		if ((code->flags & VM_CODE_LAZY) != 0U)
			return ENOTSUP;

		/* Looks at each constant that is a cell. */
		for (constant = 0; constant < code->constant_count; constant++) {
			is_cell = vm_value_is_cell(code->constants[constant]);
			if (!is_cell)
				continue;
			cell = vm_value_as_cell(code->constants[constant]);

			/* A string is numbered when the unit is described. */
			if (cell->type == &vm_string_type)
				continue;

			/* A BigInt is numbered when the unit is described. */
			if (cell->type == &vm_bigint_type)
				continue;

			/* Anything else than a code unit has no form in a template. */
			if (cell->type != &vm_code_type)
				return ENOTSUP;

			/* A code unit is listed once, however many units hold it. */
			error = template_map_put(&builder->codes, cell, builder->list_count, &found);
			if (error == EEXIST)
				continue;
			if (error != 0)
				return error;
			error = template_list_add(builder, (struct vm_code *)cell);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: every code unit is in the list. */
	return 0;
}

/* Appends a code unit to the builder's list and numbers it. */
static int
template_list_add(
	struct template_builder *builder,
	struct vm_code *code)
{
	struct vm_code **grown;
	uint32_t found;
	int error;

	/* Makes room in the list. */
	if (builder->list_count == builder->list_capacity) {
		grown = realloc(builder->list, ((size_t)builder->list_capacity + TEMPLATE_GROW) * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		builder->list = grown;
		builder->list_capacity += TEMPLATE_GROW;
	}

	/* Numbers the unit, unless the collection numbered it already (the program is numbered here). */
	if (builder->list_count == 0U) {
		error = template_map_put(&builder->codes, code, 0, &found);
		if (error != 0)
			return error;
	}

	/* Appends it. */
	builder->list[builder->list_count] = code;
	builder->list_count++;
	return 0;
}

/*
 * Finds a string's number in the template, adding the string to it when it
 * is new.
 *
 * The same cell is the same string, so a string that two units hold stays
 * one string in each heap that instantiates the template.
 */
static int
template_string_index(
	struct template_builder *builder,
	const struct vm_string *string,
	uint32_t *index)
{
	struct vm_template *template;
	struct template_string *grown;
	size_t before;
	uint32_t found;
	int error;

	/* Looks the cell up, and numbers it as the next string when it is new. */
	template = builder->template;
	error = template_map_put(&builder->strings, string, template->string_count, &found);
	if (error == EEXIST) {
		*index = found;
		return 0;
	}
	if (error != 0)
		return error;

	/* Makes room for the string's description. */
	if (template->string_count == builder->string_capacity) {
		grown = realloc(template->strings, ((size_t)builder->string_capacity + TEMPLATE_GROW) * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		template->strings = grown;
		builder->string_capacity += TEMPLATE_GROW;
	}

	/* Appends the string's units to the pool. */
	before = builder->units.length;
	error = vm_string_append_units(string, &builder->units);
	if (error != 0)
		return error;

	/* Describes the string: where its units are, and whether a heap must intern it. */
	template->strings[template->string_count].offset = (uint32_t)before;
	template->strings[template->string_count].length = (uint32_t)(builder->units.length - before);
	template->strings[template->string_count].atom = (string->flags & VM_STRING_ATOM) != 0U ? 1U : 0U;
	*index = template->string_count;
	template->string_count++;
	return 0;
}

/* Finds a BigInt's number in the template, adding the BigInt to it when it is new. */
static int
template_bigint_index(
	struct template_builder *builder,
	const struct vm_bigint *big,
	uint32_t *index)
{
	struct vm_template *template;
	struct template_bigint *grown;
	uint32_t *limbs;
	uint32_t found;
	int error;

	/* Looks the cell up, and numbers it as the next BigInt when it is new. */
	template = builder->template;
	error = template_map_put(&builder->bigints, big, template->bigint_count, &found);
	if (error == EEXIST) {
		*index = found;
		return 0;
	}
	if (error != 0)
		return error;

	/* Makes room for the BigInt's description. */
	if (template->bigint_count == builder->bigint_capacity) {
		grown = realloc(template->bigints, ((size_t)builder->bigint_capacity + TEMPLATE_GROW) * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		template->bigints = grown;
		builder->bigint_capacity += TEMPLATE_GROW;
	}

	/* Makes room for its limbs in the pool. */
	if (builder->limb_count + big->length > builder->limb_capacity) {
		limbs = realloc(builder->limbs, (builder->limb_capacity + big->length + TEMPLATE_GROW) * sizeof(*limbs));
		if (limbs == NULL)
			return ENOMEM;
		builder->limbs = limbs;
		builder->limb_capacity += big->length + TEMPLATE_GROW;
	}

	/* Appends the limbs, which follow the cell's header. */
	if (big->length != 0U)
		memcpy(builder->limbs + builder->limb_count, big + 1, (size_t)big->length * sizeof(*limbs));

	/* Describes the BigInt: where its limbs are, how many, and its sign. */
	template->bigints[template->bigint_count].offset = (uint32_t)builder->limb_count;
	template->bigints[template->bigint_count].length = big->length;
	template->bigints[template->bigint_count].negative = big->negative;
	builder->limb_count += big->length;
	*index = template->bigint_count;
	template->bigint_count++;
	return 0;
}

/* Describes one code unit of the list: its counts, its arrays, its name and its constants. */
static int
template_fill_code(
	struct template_builder *builder,
	uint32_t index)
{
	struct template_code *description;
	struct vm_code *code;
	struct vm_cell *cell;
	uint32_t constant;
	int is_cell;
	int error;

	/* The counts and the arrays, which the template takes over from the code unit. */
	code = builder->list[index];
	description = &builder->template->codes[index];
	description->words = code->words;
	description->handlers = code->handlers;
	description->positions = code->positions;
	description->word_count = code->word_count;
	description->register_count = code->register_count;
	description->parameter_count = code->parameter_count;
	description->constant_count = code->constant_count;
	description->handler_count = code->handler_count;
	description->position_count = code->position_count;
	description->flags = code->flags;
	description->arguments_register = code->arguments_register;
	description->length = code->length;

	/*
	 * The name.  A template keeps no inferred name: it is made of the
	 * browser's own code, which the compiler gives none (no frame of that
	 * code is ever shown).
	 */
	assert(code->inferred_name == NULL);
	description->name = TEMPLATE_NONE;
	if (code->name != NULL) {
		error = template_string_index(builder, code->name, &description->name);
		if (error != 0)
			return error;
	}

	/* The constants. */
	description->constants = calloc((size_t)code->constant_count + 1U, sizeof(*description->constants));
	if (description->constants == NULL)
		return ENOMEM;
	for (constant = 0; constant < code->constant_count; constant++) {
		/* A number, undefined, null or a boolean has no cell to replace. */
		is_cell = vm_value_is_cell(code->constants[constant]);
		if (!is_cell) {
			description->constants[constant].kind = TEMPLATE_VALUE;
			description->constants[constant].bits = code->constants[constant];
			continue;
		}

		/* A code unit is told by its number in the list. */
		cell = vm_value_as_cell(code->constants[constant]);
		if (cell->type == &vm_code_type) {
			description->constants[constant].kind = TEMPLATE_CODE;
			description->constants[constant].index = template_map_get(&builder->codes, cell);

			/* A code unit that was not listed cannot be found again in a heap. */
			if (description->constants[constant].index == TEMPLATE_NONE)
				return EINVAL;
			continue;
		}

		/* A BigInt is told by its number in the template. */
		if (cell->type == &vm_bigint_type) {
			description->constants[constant].kind = TEMPLATE_BIGINT;
			error = template_bigint_index(builder, (const struct vm_bigint *)cell, &description->constants[constant].index);
			if (error != 0)
				return error;
			continue;
		}

		/* A string is told by its number in the template. */
		description->constants[constant].kind = TEMPLATE_STRING;
		error = template_string_index(builder, (const struct vm_string *)cell, &description->constants[constant].index);
		if (error != 0)
			return error;
	}

	/* Succeeded: the unit is described. */
	return 0;
}

/* Sets or clears, on every code unit of the list, the mark that its arrays belong to the template. */
static void
template_mark(
	const struct template_builder *builder,
	int shared)
{
	uint32_t index;

	/* Marks or unmarks each code unit. */
	for (index = 0; index < builder->list_count; index++) {
		if (shared)
			builder->list[index]->flags |= VM_CODE_SHARED;
		else
			builder->list[index]->flags &= ~VM_CODE_SHARED;
	}
}

/* Frees a template that was never published: its descriptions, strings and pool, not the arrays of the code. */
static void
template_free(
	struct vm_template *template)
{
	uint32_t index;

	/* Each code unit's constants. */
	if (template->codes != NULL) {
		for (index = 0; index < template->code_count; index++)
			free(template->codes[index].constants);
	}

	/* The rest. */
	free(template->codes);
	free(template->strings);
	free(template->units);
	free(template->bigints);
	free(template->limbs);
	free(template);
}

/*
 * Makes the cell of a code unit in a heap, with its counts and its shared
 * arrays and constants that are all empty.
 *
 * It does not allocate from the heap again, so the caller can store the
 * cell where the heap reaches it before the next allocation.
 */
static struct vm_code *
template_code_cell(
	struct vm_heap *heap,
	const struct template_code *source)
{
	struct vm_code *made;

	/* The cell, which the heap clears to zero. */
	made = vm_heap_alloc(heap, &vm_code_type, sizeof(*made));
	if (made == NULL)
		return NULL;
	vm_jit_code_init(heap, made);

	/* The counts, and the arrays that the template owns (the mark keeps the cell from freeing them). */
	made->flags = source->flags | VM_CODE_SHARED;
	made->word_count = source->word_count;
	made->register_count = source->register_count;
	made->parameter_count = source->parameter_count;
	made->handler_count = source->handler_count;
	made->position_count = source->position_count;
	made->arguments_register = source->arguments_register;
	made->length = source->length;
	made->words = (uint32_t *)source->words;
	made->handlers = (struct vm_handler *)source->handlers;
	made->positions = (struct vm_position *)source->positions;

	/* The constants, all empty (which is no cell) until they are filled; the count is set after, since a collection reads that many. */
	made->constants = calloc((size_t)source->constant_count + 1U, sizeof(vm_value));
	if (made->constants == NULL)
		return NULL;
	made->constant_count = source->constant_count;

	/* Succeeded: the cell. */
	return made;
}

/* Marks the cells the memo keeps by value: they stay where they are while the memo has their addresses. */
static void
template_memo_trace(
	struct vm_heap *heap,
	void *context)
{
	const struct template_memo *memo;
	uint32_t index;

	/* The strings and the BigInts made so far. */
	memo = context;
	for (index = 0; index < memo->string_count; index++) {
		if (memo->strings[index] != NULL)
			vm_heap_mark(heap, &memo->strings[index]->cell);
	}
	for (index = 0; index < memo->bigint_count; index++) {
		if (memo->bigints[index] != NULL)
			vm_heap_mark(heap, &memo->bigints[index]->cell);
	}
}

/* Gives the heap's string for a number of the template, making it once as a string or an atom. */
static struct vm_string *
template_string_cell(
	struct vm_heap *heap,
	const struct vm_template *template,
	struct template_memo *memo,
	uint32_t index)
{
	const struct template_string *description;
	const uint16_t *units;

	/* A string made already is the same cell for every unit that holds it. */
	if (memo->strings[index] != NULL)
		return memo->strings[index];

	/*
	 * An atom is interned in this heap, so that its pointer compares equal to every other use of it.  Any other
	 * string is made old, as the code that holds it is: the memo keeps its address while later cells are made.
	 */
	description = &template->strings[index];
	units = template_no_units;
	if (description->length != 0U)
		units = template->units + description->offset;
	if (description->atom != 0U)
		memo->strings[index] = vm_atom_from_units(heap, units, description->length);
	else
		memo->strings[index] = vm_string_from_units_old(heap, units, description->length);

	/* The string, or NULL when the heap is full. */
	return memo->strings[index];
}

/* Gives the heap's BigInt for a number of the template, making it once. */
static struct vm_bigint *
template_bigint_cell(
	struct vm_heap *heap,
	const struct vm_template *template,
	struct template_memo *memo,
	uint32_t index)
{
	const struct template_bigint *description;
	struct vm_bigint *big;

	/* A BigInt made already is the same cell for every unit that holds it. */
	if (memo->bigints[index] != NULL)
		return memo->bigints[index];

	/* The cell, with the limbs after its header, made old (the memo keeps its address); the heap clears it. */
	description = &template->bigints[index];
	big = vm_heap_alloc_old(heap, &vm_bigint_type, sizeof(*big) + (size_t)description->length * sizeof(uint32_t));
	if (big == NULL)
		return NULL;
	big->length = description->length;
	big->negative = description->negative;
	if (description->length != 0U)
		memcpy(big + 1, template->limbs + description->offset, (size_t)description->length * sizeof(uint32_t));
	memo->bigints[index] = big;

	/* The BigInt. */
	return big;
}

/*
 * Fills the name and the constants of one code unit of a template made in a
 * heap.
 *
 * The unit is reachable, so each cell made here is stored into it, or into
 * the unit it belongs to, at once.
 */
static int
template_fill_cell(
	struct vm_heap *heap,
	const struct vm_template *template,
	struct vm_code **made,
	struct template_memo *memo,
	uint32_t index)
{
	const struct template_code *source;
	struct vm_code *target;
	struct vm_string *string;
	struct vm_bigint *big;
	uint32_t constant;
	uint32_t child;

	/* A unit is made by the unit that holds it, which comes before it. */
	source = &template->codes[index];
	target = made[index];
	if (target == NULL)
		return EINVAL;

	/* The name. */
	if (source->name != TEMPLATE_NONE) {
		string = template_string_cell(heap, template, memo, source->name);
		if (string == NULL)
			return ENOMEM;
		target->name = string;
		vm_heap_barrier(heap, &target->cell, string);
	}

	/* The constants, each with its barrier before the next allocation (the unit may be older than the cells made for it). */
	for (constant = 0; constant < source->constant_count; constant++) {
		/* A number, undefined, null or a boolean is the same in every heap. */
		if (source->constants[constant].kind == TEMPLATE_VALUE) {
			target->constants[constant] = source->constants[constant].bits;
			continue;
		}

		/* A string of this heap. */
		if (source->constants[constant].kind == TEMPLATE_STRING) {
			string = template_string_cell(heap, template, memo, source->constants[constant].index);
			if (string == NULL)
				return ENOMEM;
			target->constants[constant] = vm_value_cell(string);
			vm_heap_barrier(heap, &target->cell, string);
			continue;
		}

		/* A BigInt of this heap. */
		if (source->constants[constant].kind == TEMPLATE_BIGINT) {
			big = template_bigint_cell(heap, template, memo, source->constants[constant].index);
			if (big == NULL)
				return ENOMEM;
			target->constants[constant] = vm_value_cell(big);
			vm_heap_barrier(heap, &target->cell, big);
			continue;
		}

		/* A code unit of this heap, made when the first unit that holds it asks for it. */
		child = source->constants[constant].index;
		if (made[child] == NULL) {
			made[child] = template_code_cell(heap, &template->codes[child]);
			if (made[child] == NULL)
				return ENOMEM;
		}
		target->constants[constant] = vm_value_cell(made[child]);
		vm_heap_barrier(heap, &target->cell, made[child]);
	}

	/* Succeeded: the unit is filled. */
	return 0;
}
