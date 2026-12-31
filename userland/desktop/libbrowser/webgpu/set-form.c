/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shapes of the descriptors of a device's pipelines: their making from the
 * rows the translation of each stage asks for, their sharing, and the order of
 * the dynamic offsets of a set.
 */

#include "webgpu/set-form.h"

#include "webgpu/session.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The numbers that FNV-1a starts from and multiplies by. */
#define FORM_HASH_BASIS		0xcbf29ce484222325ULL
#define FORM_HASH_PRIME		0x100000001b3ULL

/* The values of one entry that tell two shapes apart. */
#define FORM_FIELDS		11U

/* One row while a shape is made: the entry, and what orders and merges it. */
struct form_row {
	struct webgpu_form_entry made;
	uint32_t binding, sampler_binding;	/* of the variables in their groups */
	uint32_t variable, sampler;		/* the VAR nodes in the stage that added it */
};

static int form_rows_add(const struct webgpu_pipeline_layout *layout, const struct webgpu_stage *stage, struct wb_vector *rows);
static void form_row_fill(const struct webgpu_pipeline_layout *layout, const struct webgpu_stage *stage, const struct wgsl_binding *binding, struct form_row *row);
static const struct webgpu_need *form_need(const struct webgpu_stage *stage, uint32_t variable);
static struct form_row *form_row_find(const struct wb_vector *rows, const struct form_row *wanted);
static int form_row_order(const void *left, const void *right);
static void form_number(const struct webgpu_pipeline_layout *layout, const struct wb_vector *rows, struct webgpu_stage *stage);
static int form_build(struct wb_vector *rows, struct webgpu_form *form);
static void form_fields(const struct webgpu_form_entry *entry, uint32_t *fields);
static uint64_t form_hash(const struct webgpu_form *form);
static int form_same(const struct webgpu_form *left, const struct webgpu_form *right);

/*
 * Gives the shape of the stages of a pipeline, whose layout they were checked
 * against, and writes the set and binding of every row of each stage for the
 * translation.  The shape may be one another pipeline already has; it is given
 * up with webgpu_form_drop.
 */
int
webgpu_form_make(
	struct webgpu_device *device,
	const struct webgpu_pipeline_layout *layout,
	struct webgpu_stage *stages,
	uint32_t count,
	struct webgpu_form **form)
{
	struct wb_vector rows;
	struct webgpu_form *made;
	struct webgpu_form **kept;
	struct webgpu_form *other;
	uint32_t index;
	size_t place;
	int same;
	int error;

	*form = NULL;

	/* The rows of each stage, merged where two stages use the same resources. */
	wb_vector_init(&rows, sizeof(struct form_row));
	error = 0;
	for (index = 0U; index < count; index++) {
		if (stages[index].bindings.count == 0U)
			error = wgsl_emit_bindings(stages[index].validated, stages[index].entry, &stages[index].bindings);
		if (error != 0)
			break;
		error = form_rows_add(layout, &stages[index], &rows);
		if (error != 0)
			break;
	}
	if (error != 0) {
		wb_vector_release(&rows);
		return error;
	}

	/* The order of the sets and of their bindings. */
	if (rows.count > 1U)
		qsort(rows.items, rows.count, sizeof(struct form_row), form_row_order);

	/* The shape of the rows. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL) {
		wb_vector_release(&rows);
		return ENOMEM;
	}
	error = form_build(&rows, made);
	if (error != 0) {
		wb_vector_release(&rows);
		free(made);
		return error;
	}

	/* The numbers, for the translation of each stage. */
	for (index = 0U; index < count; index++)
		form_number(layout, &rows, &stages[index]);
	wb_vector_release(&rows);

	/* One the device has already serves as well. */
	for (place = 0U; place < device->forms.count; place++) {
		kept = wb_vector_at(&device->forms, place);
		other = *kept;
		same = form_same(made, other);
		if (same) {
			wb_vector_release(&made->entries);
			free(made);
			other->uses++;
			*form = other;
			return 0;
		}
	}

	/* A new one, numbered for as long as the session lives. */
	error = wb_vector_push(&device->forms, &made);
	if (error != 0) {
		wb_vector_release(&made->entries);
		free(made);
		return error;
	}
	device->session->next_id++;
	made->id = device->session->next_id;
	made->uses = 1U;

	/* Succeeded: the shape is the caller's to drop. */
	*form = made;
	return 0;
}

/*
 * Gives up a pipeline's use of a shape; the last one takes it off the device
 * and frees it with what the backend made of it.
 */
void
webgpu_form_drop(
	struct webgpu_device *device,
	struct webgpu_form *form)
{
	struct webgpu_form **kept;
	size_t place;

	assert(form->uses > 0U);

	/* Others still have it. */
	form->uses--;
	if (form->uses != 0U)
		return;

	/* Off the device's list. */
	for (place = 0U; place < device->forms.count; place++) {
		kept = wb_vector_at(&device->forms, place);
		if (*kept != form)
			continue;

		memmove(kept, kept + 1, (device->forms.count - place - 1U) * sizeof(*kept));
		device->forms.count--;
		break;
	}

	/* What the backend made, then the shape itself. */
	if (form->release != NULL)
		form->release(form->native);
	wb_vector_release(&form->entries);
	free(form);
}

/*
 * The dynamic offsets of one set, in the order of its bindings, out of those
 * its bind group was set with.  Only buffers are dynamic, and a buffer is in
 * the set of its group, so one group's offsets are all a set needs.
 */
uint32_t
webgpu_run_offsets(
	const struct webgpu_form *form,
	uint32_t set,
	const uint32_t *offsets,
	uint32_t *out)
{
	const struct webgpu_form_entry *entry;
	uint32_t index;
	uint32_t count;

	/* The set's entries are in the order of their bindings. */
	count = 0U;
	for (index = form->first[set]; index < form->first[set + 1U]; index++) {
		entry = wb_vector_at(&form->entries, index);
		if (entry->dynamic == 0U)
			continue;

		out[count] = offsets[entry->offset_from];
		count++;
	}

	/* The number given. */
	return count;
}

/* Adds one stage's rows, or its stage bit to the rows another stage added. */
static int
form_rows_add(
	const struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage *stage,
	struct wb_vector *rows)
{
	const struct wgsl_binding *bindings;
	struct form_row row;
	struct form_row *found;
	size_t index;
	int error;

	/* Each row of the translation. */
	bindings = stage->bindings.items;
	for (index = 0U; index < stage->bindings.count; index++) {
		form_row_fill(layout, stage, &bindings[index], &row);

		/* The same resources in another stage are one descriptor. */
		found = form_row_find(rows, &row);
		if (found != NULL) {
			found->made.stages |= row.made.stages;
			continue;
		}

		error = wb_vector_push(rows, &row);
		if (error != 0)
			return error;
	}

	/* Succeeded: the stage's rows are in. */
	return 0;
}

/* Describes one row: its set, where its resources are in the layout, and what it is. */
static void
form_row_fill(
	const struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage *stage,
	const struct wgsl_binding *binding,
	struct form_row *row)
{
	const struct webgpu_group_layout *group;
	const struct webgpu_layout_entry *found;
	const struct webgpu_need *need;
	const struct webgpu_need *sampler;
	uint32_t place;
	uint32_t other;

	memset(row, 0, sizeof(*row));
	row->variable = binding->variable;
	row->sampler = binding->sampler;

	/* The buffer or texture: the stage's check saw that the layout has it. */
	need = form_need(stage, binding->variable);
	group = layout->groups[need->group];
	found = webgpu_layout_find(group, need->binding);
	assert(found != NULL);
	place = (uint32_t)(found - group->entries);

	row->binding = need->binding;
	row->made.set = (uint8_t)need->group;
	row->made.group = (uint8_t)need->group;
	row->made.place = place;
	row->made.sampler_place = UINT32_MAX;
	row->made.dynamic = found->dynamic;
	row->made.entry = *found;

	/* The dynamic offsets of the group come in the order of its entries. */
	for (other = 0U; other < place; other++) {
		if (group->entries[other].dynamic != 0U)
			row->made.offset_from++;
	}

	/* The stage that uses it; WEBGPU_STAGE_ bits are in the order of enum wgsl_shader. */
	row->made.stages = 1U << stage->entry->shader;

	/* A sampler moves the pair to the higher of the two groups. */
	if (binding->sampler == 0U)
		return;

	sampler = form_need(stage, binding->sampler);
	group = layout->groups[sampler->group];
	found = webgpu_layout_find(group, sampler->binding);
	assert(found != NULL);
	row->sampler_binding = sampler->binding;
	row->made.sampler_group = (uint8_t)sampler->group;
	row->made.sampler_place = (uint32_t)(found - group->entries);

	/* The pair goes in the higher set. */
	if (sampler->group > need->group)
		row->made.set = (uint8_t)sampler->group;
}

/* The need of a resource variable of a stage; every row's variables have one. */
static const struct webgpu_need *
form_need(
	const struct webgpu_stage *stage,
	uint32_t variable)
{
	const struct webgpu_need *need;
	size_t index;

	/* The list is short. */
	for (index = 0U; index < stage->needs.count; index++) {
		need = wb_vector_at(&stage->needs, index);
		if (need->variable == variable)
			return need;
	}

	/* Not reached: the translation asks only for what the stage uses. */
	assert(0);
	return NULL;
}

/* The row of the same resources, or NULL. */
static struct form_row *
form_row_find(
	const struct wb_vector *rows,
	const struct form_row *wanted)
{
	struct form_row *row;
	size_t index;

	/* Resources are told apart by their groups and bindings, not by the variables of one stage. */
	for (index = 0U; index < rows->count; index++) {
		row = wb_vector_at(rows, index);
		if (row->made.group != wanted->made.group || row->binding != wanted->binding)
			continue;
		if ((row->made.sampler_place == UINT32_MAX) != (wanted->made.sampler_place == UINT32_MAX))
			continue;
		if (row->made.sampler_group != wanted->made.sampler_group || row->sampler_binding != wanted->sampler_binding)
			continue;

		return row;
	}

	/* None yet. */
	return NULL;
}

/* Orders rows by set, the variable's binding and group, then the sampler's group and binding; none first. */
static int
form_row_order(
	const void *left,
	const void *right)
{
	const struct form_row *first;
	const struct form_row *second;
	uint32_t a[6];
	uint32_t b[6];
	uint32_t index;

	first = left;
	second = right;
	a[0] = first->made.set;
	a[1] = first->binding;
	a[2] = first->made.group;
	a[3] = first->made.sampler_group;
	a[4] = first->sampler_binding;
	a[5] = first->made.sampler_place != UINT32_MAX;
	b[0] = second->made.set;
	b[1] = second->binding;
	b[2] = second->made.group;
	b[3] = second->made.sampler_group;
	b[4] = second->sampler_binding;
	b[5] = second->made.sampler_place != UINT32_MAX;

	/* The first difference decides. */
	for (index = 0U; index < 6U; index++) {
		if (a[index] < b[index])
			return -1;
		if (a[index] > b[index])
			return 1;
	}

	/* The same resources never come twice. */
	return 0;
}

/* Writes the set and binding of the ordered rows into each row of a stage. */
static void
form_number(
	const struct webgpu_pipeline_layout *layout,
	const struct wb_vector *rows,
	struct webgpu_stage *stage)
{
	struct wgsl_binding *bindings;
	const struct form_row *found;
	struct form_row row;
	size_t index;

	/* Each row of the stage is one of the merged ones. */
	bindings = stage->bindings.items;
	for (index = 0U; index < stage->bindings.count; index++) {
		form_row_fill(layout, stage, &bindings[index], &row);
		found = form_row_find(rows, &row);
		assert(found != NULL);
		bindings[index].set = found->made.set;
		bindings[index].binding = found->made.binding;
	}
}

/* Numbers the ordered rows set by set and puts their entries into a new shape. */
static int
form_build(
	struct wb_vector *rows,
	struct webgpu_form *form)
{
	struct form_row *row;
	uint32_t set;
	uint32_t next;
	uint32_t binding;
	size_t index;
	int error;

	wb_vector_init(&form->entries, sizeof(struct webgpu_form_entry));

	/* Each set's bindings from 0, with the lower groups it looks into. */
	next = 0U;
	for (index = 0U; index < rows->count; index++) {
		row = wb_vector_at(rows, index);
		set = row->made.set;
		while (next <= set) {
			form->first[next] = (uint32_t)index;
			next++;
		}

		binding = (uint32_t)index - form->first[set];
		row->made.binding = binding;

		/* The lower groups the set looks into. */
		if (row->made.group < set)
			form->sees[set] |= (uint8_t)(1U << row->made.group);
		if (row->made.sampler_place != UINT32_MAX && row->made.sampler_group < set)
			form->sees[set] |= (uint8_t)(1U << row->made.sampler_group);

		error = wb_vector_push(&form->entries, &row->made);
		if (error != 0) {
			wb_vector_release(&form->entries);
			return error;
		}
	}

	/* The sets past the last one are empty. */
	while (next <= WEBGPU_FORM_SETS) {
		form->first[next] = (uint32_t)rows->count;
		next++;
	}
	form->hash = form_hash(form);

	/* Succeeded: the shape holds the entries. */
	return 0;
}

/* The values of an entry that decide what is made of it and written into it. */
static void
form_fields(
	const struct webgpu_form_entry *entry,
	uint32_t *fields)
{
	fields[0] = entry->set;
	fields[1] = entry->binding;
	fields[2] = entry->group;
	fields[3] = entry->place;
	fields[4] = entry->sampler_group;
	fields[5] = entry->sampler_place;
	fields[6] = entry->dynamic;
	fields[7] = entry->offset_from;
	fields[8] = entry->stages;
	fields[9] = entry->entry.kind;

	/* A GPU may take one format of a storage texture and not another. */
	fields[10] = entry->entry.format;
}

/* The FNV-1a hash of the entries' values. */
static uint64_t
form_hash(
	const struct webgpu_form *form)
{
	const struct webgpu_form_entry *entry;
	uint32_t fields[FORM_FIELDS];
	uint64_t hash;
	size_t index;
	uint32_t field;

	/* Each value of each entry in order. */
	hash = FORM_HASH_BASIS;
	for (index = 0U; index < form->entries.count; index++) {
		entry = wb_vector_at(&form->entries, index);
		form_fields(entry, fields);
		for (field = 0U; field < FORM_FIELDS; field++) {
			hash ^= fields[field];
			hash *= FORM_HASH_PRIME;
		}
	}

	/* The hash of the whole. */
	return hash;
}

/* Whether two shapes ask the same of the GPU and of the bind groups. */
static int
form_same(
	const struct webgpu_form *left,
	const struct webgpu_form *right)
{
	const struct webgpu_form_entry *first;
	const struct webgpu_form_entry *second;
	uint32_t a[FORM_FIELDS];
	uint32_t b[FORM_FIELDS];
	size_t index;
	int differs;

	/* The hash and the number of entries tell most apart. */
	if (left->hash != right->hash || left->entries.count != right->entries.count)
		return 0;

	for (index = 0U; index < left->entries.count; index++) {
		first = wb_vector_at(&left->entries, index);
		second = wb_vector_at(&right->entries, index);
		form_fields(first, a);
		form_fields(second, b);
		differs = memcmp(a, b, sizeof(a));
		if (differs != 0)
			return 0;
	}

	/* Every value of every entry is the same. */
	return 1;
}
