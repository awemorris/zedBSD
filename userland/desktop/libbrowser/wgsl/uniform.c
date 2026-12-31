/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The uniformity analysis of a WGSL module (uniform.h): walking the functions
 * after those they call, making their graphs, following the needs of each graph
 * to what may not be uniform, and keeping what a caller must know.
 *
 * A graph is followed breadth first from a need with the marks of the nodes
 * reached shared among the needs of one severity, so each node is looked at
 * once for each severity.
 */

#include "wgsl/uniform.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals. */
#define UNIFORM_DERIVATIVE	"this function must be called where every invocation goes the same way (derivative_uniformity)"
#define UNIFORM_FLOW		"this function must be called where every invocation goes the same way"
#define UNIFORM_POINTER		"the pointer must be the same in every invocation"
#define UNIFORM_TOO_COMPLEX	"the function is too complex to check"

static int uniform_prepare(struct wgsl_uniform_run *run, struct wgsl_validator *validator);
static int uniform_severity(struct wgsl_uniform_run *run);
static int uniform_function(struct wgsl_uniform_run *run, uint32_t place);
static int uniform_parameters(struct wgsl_uniform_run *run, uint32_t function, uint32_t *count);
static int uniform_entry(const struct wgsl_uniform_run *run, uint32_t function);
static int uniform_entry_parameter(struct wgsl_uniform_run *run, uint32_t parameter, int *uniform);
static int uniform_input(const struct wgsl_uniform_run *run, uint32_t node);
static int uniform_outputs(struct wgsl_uniform_run *run, uint32_t function);
static int uniform_summarize(struct wgsl_uniform_run *run, uint32_t place, uint32_t count);
static int uniform_adjacency(struct wgsl_uniform_run *run);
static int uniform_grow(uint32_t **items, size_t *capacity, size_t wanted);
static int uniform_reach(struct wgsl_uniform_run *run, uint32_t start, uint32_t *count);
static int uniform_needs(struct wgsl_uniform_run *run, struct wgsl_uniform_summary *summary, uint32_t first, uint32_t count);
static int uniform_need_reached(struct wgsl_uniform_run *run, const struct wgsl_uniform_need *need, struct wgsl_uniform_summary *summary, uint32_t first, uint32_t count, uint32_t reached);
static void uniform_ask_set(struct wgsl_uniform_ask *ask, const struct wgsl_uniform_need *need);
static int uniform_result(struct wgsl_uniform_run *run, struct wgsl_uniform_summary *summary, uint32_t first, uint32_t count);
static int uniform_exit_summaries(struct wgsl_uniform_run *run, uint32_t first, uint32_t count);
static void uniform_next_mark(struct wgsl_uniform_run *run);

/*
 * Refuses a function that calls a derivative or a synchronization function
 * where not every invocation goes the same way, noting those a warning or an
 * information diagnostic covers.
 */
int
wgsl_uniform_validate(
	struct wgsl_validator *validator)
{
	struct wgsl_uniform_run run;
	int status;

	/* Every function's summary, made after those it calls. */
	status = wgsl_uniform_summarize_all(&run, validator);
	wgsl_uniform_release(&run);
	if (status != 0)
		return status;

	/* Succeeded: no need reaches what may not be uniform. */
	return 0;
}

/*
 * Walks every function of a module after those it calls and keeps their
 * summaries in the run, which wgsl_uniform_release frees whatever this
 * returns.  Gives 0, EINVAL after writing the error, or ENOMEM.
 */
int
wgsl_uniform_summarize_all(
	struct wgsl_uniform_run *run,
	struct wgsl_validator *validator)
{
	const struct wgsl_declared *order;
	uint32_t count;
	uint32_t place;
	int status;

	/* The arrays by node and by place. */
	status = uniform_prepare(run, validator);
	if (status != 0)
		return status;

	/* The severity the directives give a derivative. */
	status = uniform_severity(run);
	if (status != 0)
		return status;

	/* Each function, after all the functions it calls. */
	order = validator->checked->names.order;
	count = validator->checked->names.order_count;
	for (place = 0; place < count; place++) {
		if (validator->module->nodes[order[place].node].kind != WGSL_NODE_FUNCTION)
			continue;
		status = uniform_function(run, place);
		if (status != 0)
			return status;
	}

	/* Succeeded: every function is walked. */
	return 0;
}

/* Frees the arrays of a run. */
void
wgsl_uniform_release(
	struct wgsl_uniform_run *run)
{
	/* The lists and then the arrays; a NULL one is nothing. */
	wb_vector_release(&run->edges);
	wb_vector_release(&run->needs);
	wb_vector_release(&run->changes);
	wb_vector_release(&run->outs);
	wb_vector_release(&run->arguments);
	wb_vector_release(&run->summaries);
	wb_vector_release(&run->parameters);
	wb_vector_release(&run->sources);
	wb_vector_release(&run->arrivals);
	wb_vector_release(&run->closing);
	wb_vector_release(&run->carried);
	free(run->values);
	free(run->paths);
	free(run->merged);
	free(run->heads);
	free(run->targets);
	free(run->marks);
	free(run->stack);
}

/* Gives a new node of the graph, refusing a function that needs too many. */
int
wgsl_uniform_node(
	struct wgsl_uniform_run *run,
	uint32_t *made)
{
	const struct wgsl_node *nodes;
	int status;

	/* Refuses a graph past its bound, at the function's name. */
	if (run->node_count >= WGSL_MAX_UNIFORM_NODES) {
		nodes = run->validator->module->nodes;
		status = wgsl_validate_refuse_token(run->validator, nodes[run->function].token, UNIFORM_TOO_COMPLEX);
		return status;
	}
	*made = run->node_count;
	run->node_count++;

	/* Succeeded: the node is new. */
	return 0;
}

/* Adds an edge of the graph; one to or from nowhere is none. */
int
wgsl_uniform_edge(
	struct wgsl_uniform_run *run,
	uint32_t from,
	uint32_t to)
{
	const struct wgsl_node *nodes;
	struct wgsl_uniform_edge edge;
	int status;

	/* Nothing is asked of, or by, no node. */
	if (from == WGSL_UNIFORM_NOWHERE || to == WGSL_UNIFORM_NOWHERE)
		return 0;

	/* Refuses a graph past its bound, at the function's name. */
	if (run->edges.count >= WGSL_MAX_UNIFORM_EDGES) {
		nodes = run->validator->module->nodes;
		status = wgsl_validate_refuse_token(run->validator, nodes[run->function].token, UNIFORM_TOO_COMPLEX);
		return status;
	}

	/* Keeps the edge. */
	edge.from = from;
	edge.to = to;
	status = wb_vector_push(&run->edges, &edge);
	if (status != 0)
		return status;

	/* Succeeded: the edge is in the graph. */
	return 0;
}

/*
 * Gives the node that is uniform only when both of two are: one of them when
 * the other adds nothing, and a new node otherwise.  A node given here takes no
 * more edges.
 */
int
wgsl_uniform_either(
	struct wgsl_uniform_run *run,
	uint32_t first,
	uint32_t second,
	uint32_t *made)
{
	uint32_t joined;
	int status;

	/* One that is nowhere, or the same one twice, is the other alone. */
	if (first == WGSL_UNIFORM_NOWHERE || first == second) {
		*made = second;
		return 0;
	}
	if (second == WGSL_UNIFORM_NOWHERE) {
		*made = first;
		return 0;
	}

	/* What may not be uniform makes the whole so. */
	if (first == WGSL_UNIFORM_MAYBE || second == WGSL_UNIFORM_MAYBE) {
		*made = WGSL_UNIFORM_MAYBE;
		return 0;
	}

	/* A new node that leads to both. */
	status = wgsl_uniform_node(run, &joined);
	if (status != 0)
		return status;
	status = wgsl_uniform_edge(run, joined, first);
	if (status != 0)
		return status;
	status = wgsl_uniform_edge(run, joined, second);
	if (status != 0)
		return status;
	*made = joined;

	/* Succeeded: the node is new. */
	return 0;
}

/* Notes that a node must be uniform for a call of a built-in function; a node that is nowhere asks nothing. */
int
wgsl_uniform_need(
	struct wgsl_uniform_run *run,
	uint32_t target,
	uint32_t at,
	uint8_t severity,
	uint8_t rule)
{
	struct wgsl_uniform_need need;
	int status;

	/* Nothing can be asked of no node. */
	if (target == WGSL_UNIFORM_NOWHERE)
		return 0;

	/* Keeps the need, which is followed once the graph is made. */
	need.target = target;
	need.at = at;
	need.severity = severity;
	need.rule = rule;
	status = wb_vector_push(&run->needs, &need);
	if (status != 0)
		return status;

	/* Succeeded: the need is kept. */
	return 0;
}

/* Sets what a variable holds now, keeping what it held so that it can be taken back. */
int
wgsl_uniform_write(
	struct wgsl_uniform_run *run,
	uint32_t root,
	uint32_t contents)
{
	struct wgsl_uniform_change change;
	int status;

	/* What it held. */
	change.root = root;
	change.before = run->values[root];
	status = wb_vector_push(&run->changes, &change);
	if (status != 0)
		return status;
	run->values[root] = contents;

	/* Succeeded: the new contents stand. */
	return 0;
}

/* Whether a parameter is a pointer of the function space that the function writes through. */
int
wgsl_uniform_written(
	const struct wgsl_uniform_run *run,
	uint32_t parameter)
{
	const struct wgsl_checked *checked;
	const struct wgsl_type *found;

	/* Only a pointer of the function space holds contents the analysis follows. */
	checked = run->validator->checked;
	found = wgsl_type_at(&checked->types, checked->node_types[parameter]);
	if (found->kind != WGSL_TYPE_POINTER || found->count != (uint32_t)WGSL_SPACE_FUNCTION)
		return 0;

	/* And only when the memory step saw a write through it. */
	if ((run->validator->parameter_uses[parameter] & WGSL_MEMORY_WRITTEN) == 0U)
		return 0;

	/* Succeeded: the function leaves something there. */
	return 1;
}

/*
 * Ties what each written pointer parameter holds at the end to what it holds
 * here, which is done at every return and at the end of a body that can go on.
 */
int
wgsl_uniform_exits(
	struct wgsl_uniform_run *run)
{
	const struct wgsl_node *nodes;
	const uint32_t *outs;
	uint32_t parameter;
	size_t index;
	int written;
	int status;

	/* The exit nodes stand in the order of the written parameters. */
	nodes = run->validator->module->nodes;
	index = 0;
	for (parameter = nodes[run->function].a; parameter != 0U; parameter = nodes[parameter].next) {
		written = wgsl_uniform_written(run, parameter);
		if (written == 0)
			continue;
		outs = wb_vector_at(&run->outs, index);
		status = wgsl_uniform_edge(run, *outs, run->values[parameter]);
		if (status != 0)
			return status;
		index++;
	}

	/* Succeeded: the exits lead to what the parameters hold now. */
	return 0;
}

/*
 * Takes the severity the diagnostic attributes of a function, a block or a
 * statement give the derivatives' rule, which holds until the caller puts back
 * the one it had.  The attributes step has read them all, so none is refused.
 */
int
wgsl_uniform_attributes(
	struct wgsl_uniform_run *run,
	uint32_t node)
{
	const struct wgsl_node *nodes;
	enum wgsl_severity severity;
	enum wgsl_rule rule;
	uint32_t attribute;
	uint32_t severity_word;
	int status;

	/* Each diagnostic attribute, of which at most one names the rule. */
	nodes = run->validator->module->nodes;
	for (attribute = nodes[node].attributes; attribute != 0U; attribute = nodes[attribute].next) {
		if (nodes[attribute].detail != WGSL_ATTRIBUTE_DIAGNOSTIC)
			continue;
		severity_word = nodes[attribute].a;
		status = wgsl_validate_control(run->validator, severity_word, nodes[severity_word].next, &severity, &rule);
		if (status != 0)
			return status;
		if (rule == WGSL_RULE_DERIVATIVE_UNIFORMITY)
			run->severity = (uint8_t)severity;
	}

	/* Succeeded: the severity of the thing holds. */
	return 0;
}

/* Makes the arrays of a run, with one empty summary for each place. */
static int
uniform_prepare(
	struct wgsl_uniform_run *run,
	struct wgsl_validator *validator)
{
	struct wgsl_uniform_summary summary;
	uint32_t nodes;
	uint32_t places;
	uint32_t place;
	int status;

	/* Nothing is made yet, so that releasing is safe at any time. */
	memset(run, 0, sizeof(*run));
	run->validator = validator;
	wb_vector_init(&run->edges, sizeof(struct wgsl_uniform_edge));
	wb_vector_init(&run->needs, sizeof(struct wgsl_uniform_need));
	wb_vector_init(&run->changes, sizeof(struct wgsl_uniform_change));
	wb_vector_init(&run->outs, sizeof(uint32_t));
	wb_vector_init(&run->arguments, sizeof(uint32_t));
	wb_vector_init(&run->summaries, sizeof(struct wgsl_uniform_summary));
	wb_vector_init(&run->parameters, sizeof(struct wgsl_uniform_parameter));
	wb_vector_init(&run->sources, sizeof(struct wgsl_uniform_source));
	wb_vector_init(&run->arrivals, sizeof(struct wgsl_uniform_arrival));
	wb_vector_init(&run->closing, sizeof(struct wgsl_uniform_arrival));
	wb_vector_init(&run->carried, sizeof(struct wgsl_uniform_carried));

	/* The arrays by node of the tree. */
	nodes = validator->module->node_count;
	run->values = calloc(nodes, sizeof(*run->values));
	if (run->values == NULL)
		return ENOMEM;
	run->paths = calloc(nodes, sizeof(*run->paths));
	if (run->paths == NULL)
		return ENOMEM;
	run->merged = calloc(nodes, sizeof(*run->merged));
	if (run->merged == NULL)
		return ENOMEM;

	/* One summary by place, so that a callee's is found by its place. */
	places = validator->checked->names.order_count;
	memset(&summary, 0, sizeof(summary));
	for (place = 0; place < places; place++) {
		status = wb_vector_push(&run->summaries, &summary);
		if (status != 0)
			return status;
	}

	/* Succeeded: the run may walk. */
	return 0;
}

/* The severity of derivative_uniformity the module's directives give, error without one. */
static int
uniform_severity(
	struct wgsl_uniform_run *run)
{
	const struct wgsl_module *module;
	const struct wgsl_node *nodes;
	enum wgsl_severity severity;
	enum wgsl_rule rule;
	uint32_t node;
	int status;

	/* Looks at each directive of the module. */
	module = run->validator->module;
	nodes = module->nodes;
	run->first_severity = (uint8_t)WGSL_SEVERITY_ERROR;
	for (node = nodes[module->root].a; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_DIAGNOSTIC)
			continue;
		status = wgsl_validate_control(run->validator, nodes[node].a, nodes[node].b, &severity, &rule);
		if (status != 0)
			return status;

		/* Only the derivatives' rule changes what a need asks. */
		if (rule == WGSL_RULE_DERIVATIVE_UNIFORMITY)
			run->first_severity = (uint8_t)severity;
	}

	/* Succeeded: the walk starts at this severity. */
	return 0;
}

/* Makes the graph of one function, follows its needs and keeps its summary. */
static int
uniform_function(
	struct wgsl_uniform_run *run,
	uint32_t place)
{
	const struct wgsl_node *nodes;
	struct wgsl_uniform_arrival none;
	uint32_t function;
	uint32_t body;
	uint32_t after;
	uint32_t count;
	uint8_t ways;
	int status;

	/* The graph starts with the fixed nodes and nothing else. */
	nodes = run->validator->module->nodes;
	function = run->validator->checked->names.order[place].node;
	run->function = function;
	run->node_count = WGSL_UNIFORM_FIXED;
	run->severity = run->first_severity;
	run->result = WGSL_UNIFORM_NOWHERE;
	wb_vector_clear(&run->edges);
	wb_vector_clear(&run->needs);
	wb_vector_clear(&run->changes);
	wb_vector_clear(&run->outs);
	wb_vector_clear(&run->arguments);
	wb_vector_clear(&run->arrivals);
	wb_vector_clear(&run->carried);
	run->breaks = NULL;
	run->continues = NULL;

	/* An arrival's number is never 0, which ends a chain. */
	memset(&none, 0, sizeof(none));
	status = wb_vector_push(&run->arrivals, &none);
	if (status != 0)
		return status;

	/* The parameters' nodes, and the node of the result when there is one. */
	status = uniform_parameters(run, function, &count);
	if (status != 0)
		return status;
	if (nodes[function].b != 0U) {
		status = wgsl_uniform_node(run, &run->result);
		if (status != 0)
			return status;
	}
	status = uniform_outputs(run, function);
	if (status != 0)
		return status;

	/* The body, from the start's flow; one that can go on leaves what the pointers hold. */
	status = wgsl_uniform_attributes(run, function);
	if (status != 0)
		return status;
	body = nodes[function].c;
	status = wgsl_uniform_block(run, body, WGSL_UNIFORM_START, &after);
	if (status != 0)
		return status;
	ways = run->validator->validated->flows[function];
	if ((ways & WGSL_FLOW_NEXT) != 0U) {
		status = wgsl_uniform_exits(run);
		if (status != 0)
			return status;
	}

	/* What the needs reach, and what the result and the exits depend on. */
	status = uniform_summarize(run, place, count);
	if (status != 0)
		return status;

	/* Succeeded: the function's summary is kept. */
	return 0;
}

/*
 * Makes two nodes for each parameter, its value's and its contents', and notes
 * what a name of it stands for.  A parameter of an entry point is uniform or
 * not as its built-in values say.
 */
static int
uniform_parameters(
	struct wgsl_uniform_run *run,
	uint32_t function,
	uint32_t *count)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_type *found;
	uint32_t parameter;
	uint32_t value;
	uint32_t contents;
	int uniform;
	int entry;
	int status;

	/* The nodes of the parameters follow the fixed ones, two for each. */
	checked = run->validator->checked;
	nodes = run->validator->module->nodes;
	entry = uniform_entry(run, function);
	*count = 0;
	for (parameter = nodes[function].a; parameter != 0U; parameter = nodes[parameter].next) {
		status = wgsl_uniform_node(run, &value);
		if (status != 0)
			return status;
		status = wgsl_uniform_node(run, &contents);
		if (status != 0)
			return status;
		(*count)++;

		/* An entry point's input is what its built-in values say it is. */
		if (entry != 0) {
			status = uniform_entry_parameter(run, parameter, &uniform);
			if (status != 0)
				return status;
			run->values[parameter] = WGSL_UNIFORM_MAYBE;
			if (uniform != 0)
				run->values[parameter] = WGSL_UNIFORM_START;
			continue;
		}

		/* A pointer is where it points; one of the function space has contents too. */
		found = wgsl_type_at(&checked->types, checked->node_types[parameter]);
		run->paths[parameter] = value;
		run->values[parameter] = value;
		if (found->kind == WGSL_TYPE_POINTER && found->count == (uint32_t)WGSL_SPACE_FUNCTION)
			run->values[parameter] = contents;
	}

	/* Succeeded: each parameter has its nodes. */
	return 0;
}

/* Whether a function has a stage, and so is an entry point. */
static int
uniform_entry(
	const struct wgsl_uniform_run *run,
	uint32_t function)
{
	const struct wgsl_node *nodes;
	uint32_t attribute;

	/* One of the three stage attributes makes it one. */
	nodes = run->validator->module->nodes;
	for (attribute = nodes[function].attributes; attribute != 0U; attribute = nodes[attribute].next) {
		if (nodes[attribute].detail == WGSL_ATTRIBUTE_VERTEX)
			return 1;
		if (nodes[attribute].detail == WGSL_ATTRIBUTE_FRAGMENT)
			return 1;
		if (nodes[attribute].detail == WGSL_ATTRIBUTE_COMPUTE)
			return 1;
	}

	/* Succeeded: it is no entry point. */
	return 0;
}

/*
 * Whether an entry point's parameter is the same in every invocation: only
 * workgroup_id and num_workgroups are, a structure only when all its members
 * are one of the two.
 */
static int
uniform_entry_parameter(
	struct wgsl_uniform_run *run,
	uint32_t parameter,
	int *uniform)
{
	const struct wgsl_checked *checked;
	const struct wgsl_node *nodes;
	const struct wgsl_io_attributes *attributes;
	const struct wgsl_type *found;
	uint32_t member;
	int same;
	int status;

	/* A built-in value of the parameter itself. */
	checked = run->validator->checked;
	nodes = run->validator->module->nodes;
	attributes = wgsl_io_attributes_of(run->validator->validated, parameter);
	found = wgsl_type_at(&checked->types, checked->node_types[parameter]);
	if (attributes != NULL || found->kind != WGSL_TYPE_STRUCT || found->count >= run->validator->module->node_count) {
		*uniform = uniform_input(run, parameter);
		return 0;
	}

	/*
	 * A structure stands for its members, and its number is its declaration's
	 * node.  No two members hold one built-in value, so the loop stops at the
	 * first member that is neither of the two.
	 */
	*uniform = 1;
	for (member = nodes[found->count].a; member != 0U; member = nodes[member].next) {
		status = wgsl_validate_steps(run->validator, 1U);
		if (status != 0)
			return status;
		same = uniform_input(run, member);
		if (same == 0) {
			*uniform = 0;
			break;
		}
	}

	/* Succeeded: the structure is judged. */
	return 0;
}

/* Whether the input of one PARAMETER or MEMBER is workgroup_id or num_workgroups. */
static int
uniform_input(
	const struct wgsl_uniform_run *run,
	uint32_t node)
{
	const struct wgsl_io_attributes *attributes;

	/* A value with no attribute of input, such as a location, is not. */
	attributes = wgsl_io_attributes_of(run->validator->validated, node);
	if (attributes == NULL)
		return 0;
	if (attributes->builtin == WGSL_IO_WORKGROUP_ID)
		return 1;
	if (attributes->builtin == WGSL_IO_NUM_WORKGROUPS)
		return 1;

	/* Succeeded: it differs between invocations. */
	return 0;
}

/* Makes the node of what each written pointer parameter holds at the end. */
static int
uniform_outputs(
	struct wgsl_uniform_run *run,
	uint32_t function)
{
	const struct wgsl_node *nodes;
	uint32_t parameter;
	uint32_t node;
	int written;
	int status;

	/* In the order of the parameters. */
	nodes = run->validator->module->nodes;
	for (parameter = nodes[function].a; parameter != 0U; parameter = nodes[parameter].next) {
		written = wgsl_uniform_written(run, parameter);
		if (written == 0)
			continue;
		status = wgsl_uniform_node(run, &node);
		if (status != 0)
			return status;
		status = wb_vector_push(&run->outs, &node);
		if (status != 0)
			return status;
	}

	/* Succeeded: each written parameter has its exit. */
	return 0;
}

/* Follows the needs of the graph made and keeps what callers must know at the function's place. */
static int
uniform_summarize(
	struct wgsl_uniform_run *run,
	uint32_t place,
	uint32_t count)
{
	const struct wgsl_node *nodes;
	struct wgsl_uniform_summary summary;
	struct wgsl_uniform_summary *kept;
	struct wgsl_uniform_parameter parameter;
	uint32_t node;
	uint32_t first;
	int status;

	/* One entry for each parameter, empty until something reaches it. */
	nodes = run->validator->module->nodes;
	memset(&summary, 0, sizeof(summary));
	first = (uint32_t)run->parameters.count;
	summary.parameters.first = first;
	summary.parameters.count = count;
	memset(&parameter, 0, sizeof(parameter));
	for (node = nodes[run->function].a; node != 0U; node = nodes[node].next) {
		parameter.written = (uint8_t)wgsl_uniform_written(run, node);
		status = wb_vector_push(&run->parameters, &parameter);
		if (status != 0)
			return status;
	}

	/* The edges arranged by where they start, and marks for every node. */
	status = uniform_adjacency(run);
	if (status != 0)
		return status;

	/* What must be uniform, then what the result and the exits depend on. */
	status = uniform_needs(run, &summary, first, count);
	if (status != 0)
		return status;
	status = uniform_result(run, &summary, first, count);
	if (status != 0)
		return status;
	status = uniform_exit_summaries(run, first, count);
	if (status != 0)
		return status;

	/* The summary stands at the function's place. */
	kept = wb_vector_at(&run->summaries, place);
	*kept = summary;

	/* Succeeded: callers can read what they need. */
	return 0;
}

/* Makes the heads and targets of the graph and room for marks and the traversal. */
static int
uniform_adjacency(
	struct wgsl_uniform_run *run)
{
	const struct wgsl_uniform_edge *edges;
	uint32_t node;
	size_t index;
	size_t count;
	int status;

	/* Room for every node and edge. */
	count = run->node_count;
	status = uniform_grow(&run->heads, &run->heads_capacity, count + 1U);
	if (status != 0)
		return status;
	status = uniform_grow(&run->targets, &run->targets_capacity, run->edges.count + 1U);
	if (status != 0)
		return status;
	status = uniform_grow(&run->marks, &run->marks_capacity, count);
	if (status != 0)
		return status;
	status = uniform_grow(&run->stack, &run->stack_capacity, count);
	if (status != 0)
		return status;

	/* Counts the edges of each node, then turns the counts into where each begins. */
	edges = run->edges.items;
	memset(run->heads, 0, (count + 1U) * sizeof(*run->heads));
	for (index = 0; index < run->edges.count; index++)
		run->heads[edges[index].from + 1U]++;
	for (node = 1U; node <= run->node_count; node++)
		run->heads[node] += run->heads[node - 1U];

	/* Puts each target in its node's run, which leaves each head at its end. */
	for (index = 0; index < run->edges.count; index++) {
		run->targets[run->heads[edges[index].from]] = edges[index].to;
		run->heads[edges[index].from]++;
	}
	memmove(&run->heads[1], &run->heads[0], count * sizeof(*run->heads));
	run->heads[0] = 0;

	/* The marks of the last function say nothing of this one. */
	memset(run->marks, 0, count * sizeof(*run->marks));
	run->mark_number = 0;

	/* Succeeded: the graph can be followed. */
	return 0;
}

/* Makes an array long enough, keeping it when it already is. */
static int
uniform_grow(
	uint32_t **items,
	size_t *capacity,
	size_t wanted)
{
	uint32_t *made;

	/* Long enough already. */
	if (*capacity >= wanted)
		return 0;

	/* A new length of at least what is wanted. */
	made = realloc(*items, wanted * sizeof(**items));
	if (made == NULL)
		return ENOMEM;
	*items = made;
	*capacity = wanted;

	/* Succeeded: the array holds that many. */
	return 0;
}

/* Starts a traversal whose marks differ from those before. */
static void
uniform_next_mark(
	struct wgsl_uniform_run *run)
{
	/* A traversal of one graph runs far fewer times than the number can count. */
	run->mark_number++;
}

/*
 * Follows the edges from a node, breadth first, adding to the stack those not
 * reached before with this mark; *count says how many were added.  The work is
 * counted.
 */
static int
uniform_reach(
	struct wgsl_uniform_run *run,
	uint32_t start,
	uint32_t *count)
{
	uint32_t head;
	uint32_t node;
	uint32_t target;
	uint32_t edge;
	uint32_t added;
	uint32_t edges;
	int status;

	/* A node reached before with this mark adds nothing. */
	*count = 0;
	if (run->marks[start] == run->mark_number)
		return 0;
	run->marks[start] = run->mark_number;
	run->stack[0] = start;
	added = 1U;
	edges = 0;

	/* The nodes reached and not looked at yet wait after the head. */
	for (head = 0; head < added; head++) {
		node = run->stack[head];
		for (edge = run->heads[node]; edge < run->heads[node + 1U]; edge++) {
			edges++;
			target = run->targets[edge];
			if (run->marks[target] == run->mark_number)
				continue;
			run->marks[target] = run->mark_number;
			run->stack[added] = target;
			added++;
		}
	}
	*count = added;
	status = wgsl_validate_steps(run->validator, added + edges);
	if (status != 0)
		return status;

	/* Succeeded: the stack holds what was added. */
	return 0;
}

/*
 * Follows the needs of one graph, the errors before the warnings before the
 * informations and each in the order they were met.  Once a need of one
 * severity reaches what may not be uniform, a warning or an information is
 * noted and that severity is done; an error refuses the module.
 */
static int
uniform_needs(
	struct wgsl_uniform_run *run,
	struct wgsl_uniform_summary *summary,
	uint32_t first,
	uint32_t count)
{
	static const uint8_t order[] = { WGSL_SEVERITY_ERROR, WGSL_SEVERITY_WARNING, WGSL_SEVERITY_INFO };
	const struct wgsl_uniform_need *need;
	const char *text;
	size_t level;
	size_t index;
	uint32_t reached;
	int status;

	/* Each severity with marks of its own. */
	for (level = 0; level < sizeof(order) / sizeof(order[0]); level++) {
		uniform_next_mark(run);
		for (index = 0; index < run->needs.count; index++) {
			need = wb_vector_at(&run->needs, index);
			if (need->severity != order[level])
				continue;
			status = uniform_reach(run, need->target, &reached);
			if (status != 0)
				return status;

			/* A need that reaches nothing that may not be uniform asks the caller of what it reaches. */
			if (run->marks[WGSL_UNIFORM_MAYBE] != run->mark_number) {
				status = uniform_need_reached(run, need, summary, first, count, reached);
				if (status != 0)
					return status;
				continue;
			}

			/* The text of what fails, by the need's rule. */
			text = UNIFORM_FLOW;
			if (need->rule == (uint8_t)WGSL_RULE_DERIVATIVE_UNIFORMITY)
				text = UNIFORM_DERIVATIVE;
			if (need->rule == (uint8_t)WGSL_UNIFORM_RULE_POINTER)
				text = UNIFORM_POINTER;
			if (need->severity == (uint8_t)WGSL_SEVERITY_ERROR) {
				status = wgsl_validate_refuse(run->validator, need->at, text);
				return status;
			}
			status = wgsl_validate_note(run->validator, need->at, (enum wgsl_severity)need->severity,
						    (enum wgsl_rule)need->rule, text);
			if (status != 0)
				return status;
			break;
		}
	}

	/* Succeeded: no error fails. */
	return 0;
}

/* Keeps what a need asks of the flow of a call and of the parameters it reached, when nothing stronger is asked. */
static int
uniform_need_reached(
	struct wgsl_uniform_run *run,
	const struct wgsl_uniform_need *need,
	struct wgsl_uniform_summary *summary,
	uint32_t first,
	uint32_t count,
	uint32_t reached)
{
	struct wgsl_uniform_parameter *parameter;
	uint32_t index;
	uint32_t node;
	uint32_t place;

	/* Looks at the nodes the need added. */
	for (index = 0; index < reached; index++) {
		node = run->stack[index];
		if (node == WGSL_UNIFORM_START)
			uniform_ask_set(&summary->call, need);
		if (node < WGSL_UNIFORM_FIXED || node >= WGSL_UNIFORM_FIXED + 2U * count)
			continue;

		/* A node of a parameter: its value's first, its contents' second. */
		place = (node - WGSL_UNIFORM_FIXED) / 2U;
		parameter = wb_vector_at(&run->parameters, first + place);
		if (((node - WGSL_UNIFORM_FIXED) & 1U) == 0U)
			uniform_ask_set(&parameter->value, need);
		else
			uniform_ask_set(&parameter->contents, need);
	}

	/* Succeeded: what is asked is kept. */
	return 0;
}

/* Puts a need in an ask that has none yet. */
static void
uniform_ask_set(
	struct wgsl_uniform_ask *ask,
	const struct wgsl_uniform_need *need)
{
	/* The first one, the strongest, stays. */
	if (ask->at != 0U)
		return;
	ask->at = need->at;
	ask->severity = need->severity;
	ask->rule = need->rule;
}

/* What the result depends on: whether it may not be uniform, and the parameters. */
static int
uniform_result(
	struct wgsl_uniform_run *run,
	struct wgsl_uniform_summary *summary,
	uint32_t first,
	uint32_t count)
{
	struct wgsl_uniform_parameter *parameter;
	uint32_t reached;
	uint32_t index;
	uint32_t node;
	uint32_t place;
	int status;

	/* A function that gives nothing has nothing to depend on. */
	if (run->result == WGSL_UNIFORM_NOWHERE)
		return 0;

	/* Follows the result. */
	uniform_next_mark(run);
	status = uniform_reach(run, run->result, &reached);
	if (status != 0)
		return status;
	if (run->marks[WGSL_UNIFORM_MAYBE] == run->mark_number)
		summary->maybe = 1U;

	/* The parameters among what it reaches. */
	for (index = 0; index < reached; index++) {
		node = run->stack[index];
		if (node < WGSL_UNIFORM_FIXED || node >= WGSL_UNIFORM_FIXED + 2U * count)
			continue;
		place = (node - WGSL_UNIFORM_FIXED) / 2U;
		parameter = wb_vector_at(&run->parameters, first + place);
		if (((node - WGSL_UNIFORM_FIXED) & 1U) == 0U)
			parameter->returned = 1U;
		else
			parameter->returned_contents = 1U;
	}

	/* Succeeded: the result is known. */
	return 0;
}

/* What each written pointer parameter holds at the end: whether it may not be uniform, and what it comes from. */
static int
uniform_exit_summaries(
	struct wgsl_uniform_run *run,
	uint32_t first,
	uint32_t count)
{
	struct wgsl_uniform_parameter *parameter;
	const uint32_t *exit;
	struct wgsl_uniform_source source;
	uint32_t reached;
	uint32_t index;
	uint32_t node;
	uint32_t place;
	size_t output;
	int status;

	/* The written parameters in order, as their exits stand. */
	output = 0;
	for (index = 0; index < count; index++) {
		parameter = wb_vector_at(&run->parameters, first + index);
		if (parameter->written == 0U)
			continue;
		exit = wb_vector_at(&run->outs, output);
		output++;

		/* Follows the exit. */
		uniform_next_mark(run);
		status = uniform_reach(run, *exit, &reached);
		if (status != 0)
			return status;
		if (run->marks[WGSL_UNIFORM_MAYBE] == run->mark_number)
			parameter->maybe = 1U;

		/* The values and contents of parameters it comes from. */
		parameter->sources.first = (uint32_t)run->sources.count;
		for (place = 0; place < reached; place++) {
			node = run->stack[place];
			if (node < WGSL_UNIFORM_FIXED || node >= WGSL_UNIFORM_FIXED + 2U * count)
				continue;
			source.parameter = (node - WGSL_UNIFORM_FIXED) / 2U;
			source.contents = (node - WGSL_UNIFORM_FIXED) & 1U;
			status = wb_vector_push(&run->sources, &source);
			if (status != 0)
				return status;
		}
		parameter->sources.count = (uint32_t)run->sources.count - parameter->sources.first;
	}

	/* Succeeded: every exit is known. */
	return 0;
}
