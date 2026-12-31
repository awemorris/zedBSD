/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the attributes of a WGSL module say, and whether they may stand where
 * they do: which declaration may have which attribute, the group and binding
 * of a resource, the number of an override, the stage of an entry point and
 * the size of its workgroup, must_use and the diagnostic controls.  The
 * attributes of input and output are in attribute-io.c.
 *
 * The nodes are gone through once, in the order of their numbers; a parameter
 * and a result are looked at from their function, which says whether it is an
 * entry point.
 */

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals. */
#define ATTRIBUTE_MISPLACED		"this attribute cannot be used here"
#define ATTRIBUTE_EXTENSION		"this attribute needs an extension that is not available"
#define ATTRIBUTE_NO_PLACE		"a resource needs both a group and a binding"
#define ATTRIBUTE_NEGATIVE		"the value cannot be negative"
#define ATTRIBUTE_NOT_VALUE		"this is not a value"
#define ATTRIBUTE_NOT_CONSTANT		"this must be a constant expression"
#define ATTRIBUTE_NOT_OVERRIDABLE	"this must be a constant or an override expression"
#define ATTRIBUTE_NOT_INTEGER		"this must be an i32 or a u32"
#define ATTRIBUTE_NOT_I32		"the value does not fit an i32"
#define ATTRIBUTE_NOT_U32		"the value does not fit a u32"
#define ATTRIBUTE_ID_RANGE		"an id must be from 0 to 65535"
#define ATTRIBUTE_ID_USED		"the id is already used"
#define ATTRIBUTE_NOT_POSITIVE		"the value must be positive"
#define ATTRIBUTE_SIZES			"the sizes of a workgroup must be of one type"
#define ATTRIBUTE_STAGES		"a function can be of one shader stage only"
#define ATTRIBUTE_SIZE_NOT_COMPUTE	"only a compute shader has a workgroup size"
#define ATTRIBUTE_NO_SIZE		"a compute shader needs a workgroup size"
#define ATTRIBUTE_MUST_USE		"only a function that returns a value can have this attribute"
#define ATTRIBUTE_RULE_GIVEN		"the severity of this rule is already given"
#define ATTRIBUTE_UNKNOWN_RULE		"this diagnostic rule is not known"

/* The largest number an override may be given. */
#define ATTRIBUTE_MAX_ID		65535

/* The attributes each kind of declaration or statement may have, a bit for each. */
#define ATTRIBUTE_ON_VARIABLE		((1U << WGSL_ATTRIBUTE_GROUP) | (1U << WGSL_ATTRIBUTE_BINDING))
#define ATTRIBUTE_ON_OVERRIDE		(1U << WGSL_ATTRIBUTE_ID)
#define ATTRIBUTE_ON_FUNCTION		((1U << WGSL_ATTRIBUTE_VERTEX) | (1U << WGSL_ATTRIBUTE_FRAGMENT) | (1U << WGSL_ATTRIBUTE_COMPUTE) | \
					 (1U << WGSL_ATTRIBUTE_WORKGROUP_SIZE) | (1U << WGSL_ATTRIBUTE_MUST_USE) | (1U << WGSL_ATTRIBUTE_DIAGNOSTIC))
#define ATTRIBUTE_ON_VALUE		((1U << WGSL_ATTRIBUTE_BUILTIN) | (1U << WGSL_ATTRIBUTE_LOCATION) | (1U << WGSL_ATTRIBUTE_INTERPOLATE) | \
					 (1U << WGSL_ATTRIBUTE_INVARIANT))
#define ATTRIBUTE_ON_MEMBER		(ATTRIBUTE_ON_VALUE | (1U << WGSL_ATTRIBUTE_ALIGN) | (1U << WGSL_ATTRIBUTE_SIZE))
#define ATTRIBUTE_ON_STATEMENT		(1U << WGSL_ATTRIBUTE_DIAGNOSTIC)

/*
 * One diagnostic control, as it is compared with the others given for the same
 * thing: the two parts of the rule's name as they are spelled (the second is
 * empty for a name of one part), the severity and the node that gave it.
 */
struct attribute_rule {
	const char *first;
	size_t first_length;
	const char *second;
	size_t second_length;
	enum wgsl_severity severity;
	uint32_t node;
};

static int attribute_directives(struct wgsl_validator *validator);
static int attribute_diagnostics(struct wgsl_validator *validator, uint32_t node);
static int attribute_control(struct wgsl_validator *validator, struct wb_vector *rules, uint32_t node, uint32_t severity_word, uint32_t rule_word);
static int attribute_rules_given(struct wgsl_validator *validator, struct wb_vector *rules, int differing);
static int attribute_compare_rules(const void *left, const void *right);
static int attribute_compare_spellings(const char *left, size_t left_length, const char *right, size_t right_length);
static int attribute_node(struct wgsl_validator *validator, uint32_t node);
static int attribute_allowed(struct wgsl_validator *validator, uint32_t node, uint32_t allowed);
static uint32_t attribute_find(const struct wgsl_module *module, uint32_t node, enum wgsl_attribute attribute);
static int attribute_integer(struct wgsl_validator *validator, uint32_t node, int64_t *value, uint32_t *type);
static int attribute_statement(struct wgsl_validator *validator, uint32_t node);
static int attribute_variable(struct wgsl_validator *validator, uint32_t node);
static int attribute_override(struct wgsl_validator *validator, uint32_t node);
static int attribute_function(struct wgsl_validator *validator, uint32_t node);
static int attribute_stage(struct wgsl_validator *validator, uint32_t node, uint32_t *shader);
static int attribute_sizes(struct wgsl_validator *validator, uint32_t attribute);
static int attribute_value(struct wgsl_validator *validator, uint32_t node, uint32_t type, uint32_t shader);
static int attribute_compare_resources(const void *left, const void *right);
static int attribute_compare_overrides(const void *left, const void *right);
static int attribute_ids(struct wgsl_validator *validator);

/*
 * Checks the attributes of a module and its diagnostic directives, and lists
 * the resources, the overrides with a number and the input and output of the
 * entry points and structures.
 */
int
wgsl_attributes_validate(
	struct wgsl_validator *validator)
{
	struct wb_vector *resources;
	uint32_t node;
	int status;

	/* The directives stand before everything else. */
	status = attribute_directives(validator);
	if (status != 0)
		return status;

	/* Goes through the nodes, whose numbers follow the order of the source. */
	for (node = 1U; node < validator->module->node_count; node++) {
		status = attribute_node(validator, node);
		if (status != 0)
			return status;
	}

	/* The resources are listed by their places. */
	resources = &validator->validated->resources;
	if (resources->count > 1U)
		qsort(resources->items, resources->count, sizeof(struct wgsl_resource), attribute_compare_resources);

	/* The overrides are listed by their numbers, which no two may share. */
	status = attribute_ids(validator);
	if (status != 0)
		return status;

	/* Succeeded: every attribute stands where it may. */
	return 0;
}

/*
 * Reads the value of a group, binding or location attribute: a constant i32 or
 * u32 that is not negative.
 */
int
wgsl_attribute_index(
	struct wgsl_validator *validator,
	uint32_t attribute,
	int64_t *value)
{
	uint32_t argument;
	uint32_t type;
	int status;

	/* The argument is a constant integer. */
	argument = validator->module->nodes[attribute].a;
	status = attribute_integer(validator, argument, value, &type);
	if (status != 0)
		return status;

	/* An abstract one is taken as an i32. */
	if (type == WGSL_TYPE_ABSTRACT_INT && (*value > INT32_MAX || *value < INT32_MIN)) {
		status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_NOT_I32);
		return status;
	}

	/* A place is counted from 0. */
	if (*value < 0) {
		status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_NEGATIVE);
		return status;
	}

	/* Succeeded: *value is the place. */
	return 0;
}

/*
 * Reads the diagnostic directives, which may not give two severities to one
 * rule.
 */
static int
attribute_directives(
	struct wgsl_validator *validator)
{
	const struct wgsl_node *nodes;
	struct wb_vector rules;
	uint32_t directive;
	int status;

	/* Gathers what each diagnostic directive says. */
	nodes = validator->module->nodes;
	wb_vector_init(&rules, sizeof(struct attribute_rule));
	status = 0;
	for (directive = nodes[validator->module->root].a; directive != 0U; directive = nodes[directive].next) {
		if (nodes[directive].kind != WGSL_NODE_DIAGNOSTIC)
			continue;
		status = attribute_control(validator, &rules, directive, nodes[directive].a, nodes[directive].b);
		if (status != 0)
			break;
	}

	/* The same severity twice for one rule is allowed here. */
	if (status == 0)
		status = attribute_rules_given(validator, &rules, 1);
	wb_vector_release(&rules);
	if (status != 0)
		return status;

	/* Succeeded: the directives agree. */
	return 0;
}

/* Reads the diagnostic attributes of one thing, which may give each rule once. */
static int
attribute_diagnostics(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	struct wb_vector rules;
	uint32_t attribute;
	uint32_t severity_word;
	int status;

	/* Gathers what each diagnostic attribute says. */
	nodes = validator->module->nodes;
	wb_vector_init(&rules, sizeof(struct attribute_rule));
	status = 0;
	for (attribute = nodes[node].attributes; attribute != 0U; attribute = nodes[attribute].next) {
		if (nodes[attribute].detail != WGSL_ATTRIBUTE_DIAGNOSTIC)
			continue;
		severity_word = nodes[attribute].a;
		status = attribute_control(validator, &rules, attribute, severity_word, nodes[severity_word].next);
		if (status != 0)
			break;
	}

	/* A rule may not be given twice, whatever the severity. */
	if (status == 0)
		status = attribute_rules_given(validator, &rules, 0);
	wb_vector_release(&rules);
	if (status != 0)
		return status;

	/* Succeeded: each rule is given once. */
	return 0;
}

/*
 * Reads one diagnostic control, notes a rule of one part that is not known, and
 * adds it to the list to be compared.
 */
static int
attribute_control(
	struct wgsl_validator *validator,
	struct wb_vector *rules,
	uint32_t node,
	uint32_t severity_word,
	uint32_t rule_word)
{
	const struct wgsl_module *module;
	struct attribute_rule made;
	enum wgsl_severity severity;
	enum wgsl_rule rule;
	uint32_t second;
	int status;

	/* The severity must be one of the four. */
	status = wgsl_validate_control(validator, severity_word, rule_word, &severity, &rule);
	if (status != 0)
		return status;

	/* A rule of two parts that is not known belongs to another tool and says nothing. */
	module = validator->module;
	second = module->nodes[rule_word].a;
	if (rule == WGSL_RULE_UNKNOWN && second == 0U) {
		status = wgsl_validate_note(validator, rule_word, WGSL_SEVERITY_WARNING, WGSL_RULE_UNKNOWN, ATTRIBUTE_UNKNOWN_RULE);
		if (status != 0)
			return status;
	}

	/* Keeps the spelling of the rule, which is compared with others. */
	memset(&made, 0, sizeof(made));
	made.first = wgsl_module_text(module, module->nodes[rule_word].token, &made.first_length);
	made.second = "";
	if (second != 0U)
		made.second = wgsl_module_text(module, module->nodes[second].token, &made.second_length);
	made.severity = severity;
	made.node = node;
	status = wb_vector_push(rules, &made);
	if (status != 0)
		return status;

	/* Succeeded: the control is listed. */
	return 0;
}

/*
 * Refuses the first control that gives a rule an earlier one gave; when
 * differing is set, only one that gives it another severity.
 */
static int
attribute_rules_given(
	struct wgsl_validator *validator,
	struct wb_vector *rules,
	int differing)
{
	const struct attribute_rule *items;
	uint32_t given;
	size_t index;
	int order;
	int status;

	/* Sorted by their rules, the controls of one rule are next to each other. */
	if (rules->count > 1U)
		qsort(rules->items, rules->count, sizeof(struct attribute_rule), attribute_compare_rules);
	items = rules->items;
	given = 0;
	for (index = 1U; index < rules->count; index++) {
		order = attribute_compare_spellings(items[index - 1U].first, items[index - 1U].first_length,
						    items[index].first, items[index].first_length);
		if (order != 0)
			continue;
		order = attribute_compare_spellings(items[index - 1U].second, items[index - 1U].second_length,
						    items[index].second, items[index].second_length);
		if (order != 0)
			continue;
		if (differing != 0 && items[index - 1U].severity == items[index].severity)
			continue;

		/* The one that stands first in the source is told. */
		if (given == 0U || items[index].node < given)
			given = items[index].node;
	}

	/* Refuses it. */
	if (given != 0U) {
		status = wgsl_validate_refuse(validator, given, ATTRIBUTE_RULE_GIVEN);
		return status;
	}

	/* Succeeded: no rule is given twice. */
	return 0;
}

/* Orders two controls by their rules, and those of one rule by their nodes. */
static int
attribute_compare_rules(
	const void *left,
	const void *right)
{
	const struct attribute_rule *first;
	const struct attribute_rule *second;
	int order;

	/* The first part of the name, then the second. */
	first = left;
	second = right;
	order = attribute_compare_spellings(first->first, first->first_length, second->first, second->first_length);
	if (order != 0)
		return order;
	order = attribute_compare_spellings(first->second, first->second_length, second->second, second->second_length);
	if (order != 0)
		return order;

	/* The nodes keep the order of the source. */
	if (first->node < second->node)
		return -1;
	if (first->node > second->node)
		return 1;

	/* Succeeded: the two are one. */
	return 0;
}

/* Orders two spellings: by length, then by the bytes. */
static int
attribute_compare_spellings(
	const char *left,
	size_t left_length,
	const char *right,
	size_t right_length)
{
	int order;

	/* A shorter spelling is first, so bytes are compared only at equal lengths. */
	if (left_length < right_length)
		return -1;
	if (left_length > right_length)
		return 1;
	order = memcmp(left, right, left_length);

	/* Succeeded: less than, equal to or greater than 0. */
	return order;
}

/* Looks at the attributes of one node, according to its kind. */
static int
attribute_node(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_node *found;
	uint32_t type;
	int status;

	/* A parameter and a result are looked at from their function. */
	found = &validator->module->nodes[node];
	status = 0;
	switch (found->kind) {
	case WGSL_NODE_PARAMETER:
	case WGSL_NODE_RESULT:
		break;
	case WGSL_NODE_VAR:
		status = attribute_variable(validator, node);
		break;
	case WGSL_NODE_OVERRIDE:
		status = attribute_override(validator, node);
		break;
	case WGSL_NODE_FUNCTION:
		status = attribute_function(validator, node);
		break;
	case WGSL_NODE_MEMBER:
		/* A member of any structure may describe input and output. */
		status = attribute_allowed(validator, node, ATTRIBUTE_ON_MEMBER);
		if (status != 0)
			break;
		type = validator->checked->node_types[node];
		status = wgsl_attribute_io(validator, node, type);
		break;
	case WGSL_NODE_STRUCT:
		status = wgsl_attribute_locations(validator, node);
		break;
	default:
		status = attribute_statement(validator, node);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the node's attributes are read. */
	return 0;
}

/* Refuses the first attribute of a node that its kind may not have. */
static int
attribute_allowed(
	struct wgsl_validator *validator,
	uint32_t node,
	uint32_t allowed)
{
	const struct wgsl_node *nodes;
	uint32_t attribute;
	uint32_t detail;
	int status;

	/* Looks at each attribute in the order of the source. */
	nodes = validator->module->nodes;
	for (attribute = nodes[node].attributes; attribute != 0U; attribute = nodes[attribute].next) {
		detail = nodes[attribute].detail;

		/* Those of extensions this browser has none of. */
		if (detail == WGSL_ATTRIBUTE_BLEND_SRC || detail == WGSL_ATTRIBUTE_SUBGROUP_SIZE) {
			status = wgsl_validate_refuse(validator, attribute, ATTRIBUTE_EXTENSION);
			return status;
		}

		/* The others stand only where their bit is set. */
		if ((allowed & (1U << detail)) == 0U) {
			status = wgsl_validate_refuse(validator, attribute, ATTRIBUTE_MISPLACED);
			return status;
		}
	}

	/* Succeeded: every attribute may stand here. */
	return 0;
}

/* The first attribute of one kind a node has, or 0. */
static uint32_t
attribute_find(
	const struct wgsl_module *module,
	uint32_t node,
	enum wgsl_attribute attribute)
{
	uint32_t found;

	/* Looks through the list. */
	for (found = module->nodes[node].attributes; found != 0U; found = module->nodes[found].next) {
		if (module->nodes[found].detail == attribute)
			return found;
	}

	/* The node has none. */
	return 0;
}

/*
 * Reads an argument that must be a constant i32, u32 or abstract integer, and
 * gives its value and type.
 */
static int
attribute_integer(
	struct wgsl_validator *validator,
	uint32_t node,
	int64_t *value,
	uint32_t *type)
{
	const struct wgsl_checked *checked;
	union wgsl_slot slot;
	uint32_t found;
	uint32_t number;
	uint8_t stage;
	int status;

	/* The argument is a value. */
	checked = validator->checked;
	stage = checked->node_stages[node];
	if (stage == WGSL_STAGE_NONE) {
		status = wgsl_validate_refuse(validator, node, ATTRIBUTE_NOT_VALUE);
		return status;
	}

	/* It is known when the shader is made. */
	if (stage != WGSL_STAGE_CONST) {
		status = wgsl_validate_refuse(validator, node, ATTRIBUTE_NOT_CONSTANT);
		return status;
	}

	/* It is an integer. */
	found = checked->node_types[node];
	if (found != WGSL_TYPE_I32 && found != WGSL_TYPE_U32 && found != WGSL_TYPE_ABSTRACT_INT) {
		status = wgsl_validate_refuse(validator, node, ATTRIBUTE_NOT_INTEGER);
		return status;
	}

	/* Reads the value the checking worked out. */
	number = checked->node_constants[node];
	slot = wgsl_value_slot(&checked->values, number, 0U);
	*value = slot.integer;
	*type = found;

	/* Succeeded: the value and its type are read. */
	return 0;
}

/*
 * A statement or block may have diagnostic attributes only; other nodes with
 * attributes may have none.
 */
static int
attribute_statement(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_node *found;
	uint32_t allowed;
	int status;

	/* Most nodes have no attributes. */
	found = &validator->module->nodes[node];
	if (found->attributes == 0U)
		return 0;

	/* Refuses what may not stand here. */
	allowed = 0;
	if (found->kind >= WGSL_NODE_BLOCK && found->kind <= WGSL_NODE_CALL_STATEMENT)
		allowed = ATTRIBUTE_ON_STATEMENT;
	status = attribute_allowed(validator, node, allowed);
	if (status != 0)
		return status;

	/* Reads the diagnostic controls. */
	status = attribute_diagnostics(validator, node);
	if (status != 0)
		return status;

	/* Succeeded: the statement's attributes are read. */
	return 0;
}

/*
 * A resource, which is a uniform, storage or handle variable, needs a group and
 * a binding and is listed; no other variable may have them.
 */
static int
attribute_variable(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_module *module;
	const struct wgsl_type *type;
	struct wgsl_resource resource;
	uint32_t reference;
	uint32_t space;
	uint32_t group;
	uint32_t binding;
	int64_t group_value;
	int64_t binding_value;
	int status;

	/* A variable has a group, a binding or nothing. */
	status = attribute_allowed(validator, node, ATTRIBUTE_ON_VARIABLE);
	if (status != 0)
		return status;

	/* The variable's type is a reference, which tells its address space. */
	reference = validator->checked->node_types[node];
	type = wgsl_type_at(&validator->checked->types, reference);
	space = type->count;

	/* Only a resource has a place. */
	module = validator->module;
	if (space != WGSL_SPACE_UNIFORM && space != WGSL_SPACE_STORAGE && space != WGSL_SPACE_HANDLE) {
		if (module->nodes[node].attributes != 0U) {
			status = wgsl_validate_refuse(validator, module->nodes[node].attributes, ATTRIBUTE_MISPLACED);
			return status;
		}
		return 0;
	}

	/* A resource needs both. */
	group = attribute_find(module, node, WGSL_ATTRIBUTE_GROUP);
	binding = attribute_find(module, node, WGSL_ATTRIBUTE_BINDING);
	if (group == 0U || binding == 0U) {
		status = wgsl_validate_refuse_token(validator, module->nodes[node].token, ATTRIBUTE_NO_PLACE);
		return status;
	}

	/* Reads the place. */
	status = wgsl_attribute_index(validator, group, &group_value);
	if (status != 0)
		return status;
	status = wgsl_attribute_index(validator, binding, &binding_value);
	if (status != 0)
		return status;

	/* Lists the resource. */
	resource.variable = node;
	resource.group = (uint32_t)group_value;
	resource.binding = (uint32_t)binding_value;
	status = wb_vector_push(&validator->validated->resources, &resource);
	if (status != 0)
		return status;

	/* Succeeded: the resource is listed. */
	return 0;
}

/* An override may have a number, which is listed. */
static int
attribute_override(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_module *module;
	struct wgsl_override made;
	uint32_t attribute;
	uint32_t argument;
	uint32_t type;
	int64_t value;
	int status;

	/* An override has an id or nothing. */
	status = attribute_allowed(validator, node, ATTRIBUTE_ON_OVERRIDE);
	if (status != 0)
		return status;
	module = validator->module;
	attribute = attribute_find(module, node, WGSL_ATTRIBUTE_ID);
	if (attribute == 0U)
		return 0;

	/* The number is a constant of 16 bits. */
	argument = module->nodes[attribute].a;
	status = attribute_integer(validator, argument, &value, &type);
	if (status != 0)
		return status;
	if (value < 0 || value > ATTRIBUTE_MAX_ID) {
		status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_ID_RANGE);
		return status;
	}

	/* Lists the override. */
	made.node = node;
	made.id = (uint32_t)value;
	status = wb_vector_push(&validator->validated->overrides, &made);
	if (status != 0)
		return status;

	/* Succeeded: the override is listed. */
	return 0;
}

/*
 * The attributes of a function, of its parameters and of its result: the stage,
 * the workgroup size, must_use, the diagnostic controls and, for an entry
 * point, the input and output.
 */
static int
attribute_function(
	struct wgsl_validator *validator,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	uint32_t shader;
	uint32_t size;
	uint32_t must_use;
	uint32_t parameter;
	uint32_t result;
	uint32_t type;
	int status;

	/* A function has stages, a workgroup size, must_use and diagnostics. */
	status = attribute_allowed(validator, node, ATTRIBUTE_ON_FUNCTION);
	if (status != 0)
		return status;
	status = attribute_diagnostics(validator, node);
	if (status != 0)
		return status;
	status = attribute_stage(validator, node, &shader);
	if (status != 0)
		return status;

	/* Only a compute shader has a workgroup size, and every one does. */
	nodes = validator->module->nodes;
	size = attribute_find(validator->module, node, WGSL_ATTRIBUTE_WORKGROUP_SIZE);
	if (size != 0U && shader != WGSL_SHADER_COMPUTE) {
		status = wgsl_validate_refuse(validator, size, ATTRIBUTE_SIZE_NOT_COMPUTE);
		return status;
	}

	/* A compute shader without one cannot be dispatched. */
	if (size == 0U && shader == WGSL_SHADER_COMPUTE) {
		status = wgsl_validate_refuse_token(validator, nodes[node].token, ATTRIBUTE_NO_SIZE);
		return status;
	}

	/* The size a compute shader gives. */
	if (size != 0U) {
		status = attribute_sizes(validator, size);
		if (status != 0)
			return status;
	}

	/* must_use is about a value the function returns. */
	must_use = attribute_find(validator->module, node, WGSL_ATTRIBUTE_MUST_USE);
	if (must_use != 0U && nodes[node].b == 0U) {
		status = wgsl_validate_refuse(validator, must_use, ATTRIBUTE_MUST_USE);
		return status;
	}

	/* Each parameter is input of an entry point. */
	for (parameter = nodes[node].a; parameter != 0U; parameter = nodes[parameter].next) {
		type = validator->checked->node_types[parameter];
		status = attribute_value(validator, parameter, type, shader);
		if (status != 0)
			return status;
	}

	/* The result is output of one. */
	result = nodes[node].b;
	if (result != 0U) {
		type = validator->checked->node_types[nodes[result].a];
		status = attribute_value(validator, result, type, shader);
		if (status != 0)
			return status;
	}

	/* Succeeded: the function's attributes are read. */
	return 0;
}

/*
 * Finds the stage a function is an entry point of, refusing a second one;
 * *shader is WGSL_SHADER_COUNT when it has none.
 */
static int
attribute_stage(
	struct wgsl_validator *validator,
	uint32_t node,
	uint32_t *shader)
{
	const struct wgsl_node *nodes;
	uint32_t attribute;
	uint32_t stage;
	int status;

	/* Each stage attribute names one stage. */
	nodes = validator->module->nodes;
	*shader = WGSL_SHADER_COUNT;
	for (attribute = nodes[node].attributes; attribute != 0U; attribute = nodes[attribute].next) {
		if (nodes[attribute].detail == WGSL_ATTRIBUTE_VERTEX)
			stage = WGSL_SHADER_VERTEX;
		else if (nodes[attribute].detail == WGSL_ATTRIBUTE_FRAGMENT)
			stage = WGSL_SHADER_FRAGMENT;
		else if (nodes[attribute].detail == WGSL_ATTRIBUTE_COMPUTE)
			stage = WGSL_SHADER_COMPUTE;
		else
			continue;

		/* A function has at most one. */
		if (*shader != WGSL_SHADER_COUNT) {
			status = wgsl_validate_refuse(validator, attribute, ATTRIBUTE_STAGES);
			return status;
		}
		*shader = stage;
	}

	/* Succeeded: *shader is the function's stage. */
	return 0;
}

/*
 * The arguments of workgroup_size: constant or override integers of one type,
 * the constant ones positive.
 */
static int
attribute_sizes(
	struct wgsl_validator *validator,
	uint32_t attribute)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	union wgsl_slot slot;
	uint32_t argument;
	uint32_t concrete;
	uint32_t type;
	uint32_t number;
	int status;

	/* Every argument is an integer, and those of a concrete type share it. */
	checked = validator->checked;
	nodes = validator->module->nodes;
	concrete = 0;
	for (argument = nodes[attribute].a; argument != 0U; argument = nodes[argument].next) {
		/* A name that is no value is no size. */
		if (checked->node_stages[argument] == WGSL_STAGE_NONE) {
			status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_NOT_VALUE);
			return status;
		}

		/* A value of a running shader comes too late. */
		if (checked->node_stages[argument] == WGSL_STAGE_RUNTIME) {
			status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_NOT_OVERRIDABLE);
			return status;
		}

		/* The type is i32, u32 or an abstract integer. */
		type = checked->node_types[argument];
		if (type != WGSL_TYPE_I32 && type != WGSL_TYPE_U32 && type != WGSL_TYPE_ABSTRACT_INT) {
			status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_NOT_INTEGER);
			return status;
		}

		/* An abstract one takes whatever type the others have. */
		if (type == WGSL_TYPE_ABSTRACT_INT)
			continue;

		/* The first concrete type is the one all must have. */
		if (concrete != 0U && concrete != type) {
			status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_SIZES);
			return status;
		}
		concrete = type;
	}

	/* Each constant one is positive and fits the type they share. */
	for (argument = nodes[attribute].a; argument != 0U; argument = nodes[argument].next) {
		/* The value of an override is known only to the pipeline. */
		if (checked->node_stages[argument] != WGSL_STAGE_CONST)
			continue;
		number = checked->node_constants[argument];
		slot = wgsl_value_slot(&checked->values, number, 0U);

		/* An abstract one takes the type of the others, or i32. */
		type = checked->node_types[argument];
		if (type == WGSL_TYPE_ABSTRACT_INT && concrete == WGSL_TYPE_U32) {
			if (slot.integer < 0 || slot.integer > (int64_t)UINT32_MAX) {
				status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_NOT_U32);
				return status;
			}
		} else if (type == WGSL_TYPE_ABSTRACT_INT && (slot.integer > INT32_MAX || slot.integer < INT32_MIN)) {
			status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_NOT_I32);
			return status;
		}

		/* A workgroup has at least one invocation each way. */
		if (slot.integer <= 0) {
			status = wgsl_validate_refuse(validator, argument, ATTRIBUTE_NOT_POSITIVE);
			return status;
		}
	}

	/* Succeeded: the sizes agree. */
	return 0;
}

/* A parameter or result describes input and output, but only of an entry point. */
static int
attribute_value(
	struct wgsl_validator *validator,
	uint32_t node,
	uint32_t type,
	uint32_t shader)
{
	uint32_t allowed;
	int status;

	/* A function that is no entry point has none of them. */
	allowed = 0;
	if (shader != WGSL_SHADER_COUNT)
		allowed = ATTRIBUTE_ON_VALUE;
	status = attribute_allowed(validator, node, allowed);
	if (status != 0)
		return status;
	status = wgsl_attribute_io(validator, node, type);
	if (status != 0)
		return status;

	/* Succeeded: the value's input and output are read. */
	return 0;
}

/* Orders two resources by group, binding and node. */
static int
attribute_compare_resources(
	const void *left,
	const void *right)
{
	const struct wgsl_resource *first;
	const struct wgsl_resource *second;

	/* The group, then the binding. */
	first = left;
	second = right;
	if (first->group < second->group)
		return -1;
	if (first->group > second->group)
		return 1;
	if (first->binding < second->binding)
		return -1;
	if (first->binding > second->binding)
		return 1;

	/* The nodes keep the order of the source. */
	if (first->variable < second->variable)
		return -1;
	if (first->variable > second->variable)
		return 1;

	/* Succeeded: the two are one. */
	return 0;
}

/* Orders two overrides by number and node. */
static int
attribute_compare_overrides(
	const void *left,
	const void *right)
{
	const struct wgsl_override *first;
	const struct wgsl_override *second;

	/* The number, then the order of the source. */
	first = left;
	second = right;
	if (first->id < second->id)
		return -1;
	if (first->id > second->id)
		return 1;
	if (first->node < second->node)
		return -1;
	if (first->node > second->node)
		return 1;

	/* Succeeded: the two are one. */
	return 0;
}

/* Sorts the overrides by their numbers and refuses a number given twice. */
static int
attribute_ids(
	struct wgsl_validator *validator)
{
	struct wb_vector *overrides;
	const struct wgsl_override *items;
	uint32_t used;
	uint32_t attribute;
	size_t index;
	int status;

	/* Sorted, the overrides of one number are next to each other. */
	overrides = &validator->validated->overrides;
	if (overrides->count > 1U)
		qsort(overrides->items, overrides->count, sizeof(struct wgsl_override), attribute_compare_overrides);

	/* Finds the first in the source that takes a number already taken. */
	items = overrides->items;
	used = 0;
	for (index = 1U; index < overrides->count; index++) {
		if (items[index].id != items[index - 1U].id)
			continue;
		if (used == 0U || items[index].node < used)
			used = items[index].node;
	}

	/* Refuses at the number it gives. */
	if (used != 0U) {
		attribute = attribute_find(validator->module, used, WGSL_ATTRIBUTE_ID);
		status = wgsl_validate_refuse(validator, validator->module->nodes[attribute].a, ATTRIBUTE_ID_USED);
		return status;
	}

	/* Succeeded: no number is given twice. */
	return 0;
}
