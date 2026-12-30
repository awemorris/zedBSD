/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The evaluation of bc's trees.  A statement says how the run goes on: to
 * the next one, out of a loop, to its next round, out of a function, or
 * nowhere after an error.  A call binds its parameters and autos over the
 * variables and arrays of the same names (POSIX dynamic scope) and puts them
 * back when it ends; a function of bc -l reads its numbers in base 10.  An interrupt is seen at the next statement, which every
 * round of a loop and every call reaches.  A chain of operators, which the parse hangs to the left, is walked without
 * recursion.  A line of output is broken with a backslash after 68
 * characters, as bc of other systems breaks it.
 */

#include "userland/base/bc/run.h"
#include "userland/base/bc/parse.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The characters of an output line before the backslash that breaks it. */
#define OUTPUT_COLUMNS	68U

/* The bases ibase and obase may take. */
#define RUN_IBASE_MAXIMUM	16
#define RUN_OBASE_MAXIMUM	100

/*
 * How deeply calls may nest (BC_CALL_DEPTH_MAX), and how deeply statements and
 * expressions of all of them together, which bounds the stack they take.
 */
#define RUN_DEPTH_MAXIMUM	1000U
#define RUN_NESTING_MAXIMUM	20000U

/* What a parameter or an auto holds: the new value, then the one it hides. */
struct run_local {
	struct bc_decimal value;
	struct bc_array array;
};

/* A variable or an element about to be read or written. */
struct run_target {
	const struct bc_node *node;
	size_t index;		/* of an element */
};

/* How a run goes on after a statement. */
enum run_flow {
	RUN_NEXT,
	RUN_BREAK,
	RUN_CONTINUE,
	RUN_RETURN,
	RUN_ERROR
};

static enum run_flow run_statement(struct bc_machine *machine, const struct bc_node *statement);
static enum run_flow run_list(struct bc_machine *machine, const struct bc_node *statement);
static enum run_flow run_value(struct bc_machine *machine, const struct bc_node *statement);
static enum run_flow run_if(struct bc_machine *machine, const struct bc_node *statement);
static enum run_flow run_loop(struct bc_machine *machine, const struct bc_node *statement);
static int test_condition(struct bc_machine *machine, const struct bc_node *condition, int *holds);
static int evaluate_and_drop(struct bc_machine *machine, const struct bc_node *expression);
static enum run_flow run_return(struct bc_machine *machine, const struct bc_node *statement);
static void define_function(struct bc_machine *machine, struct bc_function *function);
static const struct bc_function *find_function(const struct bc_machine *machine, const char *name);
static int call_function(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *result);
static int check_arguments(struct bc_machine *machine, const struct bc_node *node, const struct bc_function *function);
static int pass_arguments(struct bc_machine *machine, const struct bc_node *node, struct run_local *locals);
static int swap_local(struct bc_machine *machine, const struct bc_name *name, struct run_local *local);
static void print_string(struct bc_machine *machine, const char *text);
static int evaluate(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *result);
static int evaluate_chain(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *result);
static int apply(struct bc_machine *machine, const struct bc_node *node, enum bc_node_kind operation, struct bc_decimal *result, const struct bc_decimal *right);
static int compare_values(struct bc_machine *machine, const struct bc_node *node, enum bc_node_kind operation, struct bc_decimal *result, const struct bc_decimal *right);
static int evaluate_assignment(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *result);
static int evaluate_adjust(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *result);
static int evaluate_call_of(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *result);
static int resolve_target(struct bc_machine *machine, const struct bc_node *node, struct run_target *target);
static int read_target(struct bc_machine *machine, const struct run_target *target, struct bc_decimal *result);
static int write_target(struct bc_machine *machine, const struct run_target *target, struct bc_decimal *value);
static int read_variable(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *result);
static int write_variable(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *value);
static struct bc_array *find_array(struct bc_machine *machine, const char *name, int create);
static int set_special(struct bc_machine *machine, const struct bc_node *node, struct bc_decimal *value);
static struct bc_variable *find_variable(struct bc_machine *machine, const char *name, int create);
static int print_value(struct bc_machine *machine, const struct bc_node *node, const struct bc_decimal *value);
static void print_text(struct bc_machine *machine, const char *text);
static void report(struct bc_machine *machine, const struct bc_node *node, const char *message);
static void report_errno(struct bc_machine *machine, const struct bc_node *node);
static int is_binary(enum bc_node_kind kind);
static int is_relation(enum bc_node_kind kind);

/* Set by an interrupt, seen by the run. */
static volatile sig_atomic_t interrupted;

/*
 * Starts a program: no variables, scale 0 and base 10.
 */
void
bc_machine_init(
	struct bc_machine *machine)
{
	/* The defaults of bc. */
	memset(machine, 0, sizeof(*machine));
	machine->ibase = 10;
	machine->obase = 10;
}

/*
 * Frees the variables of a program.
 */
void
bc_machine_free(
	struct bc_machine *machine)
{
	struct bc_function *function;
	size_t index;

	/* Each variable and the table. */
	for (index = 0; index < machine->count; index++) {
		free(machine->variables[index].name);
		bc_decimal_free(&machine->variables[index].value);
	}
	free(machine->variables);
	machine->variables = NULL;
	machine->count = 0;
	machine->capacity = 0;

	/* Each array and their table. */
	for (index = 0; index < machine->array_count; index++) {
		free(machine->arrays[index].name);
		bc_array_free(&machine->arrays[index].array);
	}
	free(machine->arrays);
	machine->arrays = NULL;
	machine->array_count = 0;
	machine->array_capacity = 0;

	/* The functions and a value left from one. */
	while (machine->functions != NULL) {
		function = machine->functions;
		machine->functions = function->next;
		bc_function_free(function);
	}
	bc_decimal_free(&machine->returned);
}

/*
 * Asks the run to stop.
 */
void
bc_run_interrupt(void)
{
	/* The next statement sees it. */
	interrupted = 1;
}

/*
 * Runs the statements of a line in order.
 */
int
bc_run(
	struct bc_machine *machine,
	struct bc_node *tree)
{
	struct bc_node *statement;
	enum run_flow flow;

	/* An interrupt from before the line is forgotten. */
	interrupted = 0;

	/* Each statement, until one fails; definitions are only here. */
	for (statement = tree; statement != NULL; statement = statement->next) {
		if (statement->kind == BC_DEFINE) {
			define_function(machine, statement->function);
			statement->function = NULL;
			continue;
		}
		flow = run_statement(machine, statement);
		if (flow == RUN_ERROR)
			return -1;
	}

	/* Succeeded: the line ran. */
	return 0;
}

/* Runs statements in order until one leaves them. */
static enum run_flow
run_list(
	struct bc_machine *machine,
	const struct bc_node *statement)
{
	enum run_flow flow;

	/* Each one that goes on to the next. */
	for (; statement != NULL; statement = statement->next) {
		flow = run_statement(machine, statement);
		if (flow != RUN_NEXT)
			return flow;
	}

	/* Succeeded: all of them. */
	return RUN_NEXT;
}

/* Runs one statement. */
static enum run_flow
run_statement(
	struct bc_machine *machine,
	const struct bc_node *statement)
{
	enum run_flow flow;

	/* An interrupt ends the line; it is no error of the program's. */
	if (interrupted) {
		fflush(stdout);
		fprintf(stderr, "bc: %s:%u: interrupted\n", machine->source, statement->line);
		return RUN_ERROR;
	}

	/* By its kind. */
	machine->nesting++;
	switch (statement->kind) {
	case BC_PRINT:
	case BC_DISCARD:
		flow = run_value(machine, statement);
		break;
	case BC_STRING:
		print_string(machine, statement->text);
		flow = RUN_NEXT;
		break;
	case BC_BLOCK:
		flow = run_list(machine, statement->body);
		break;
	case BC_IF:
		flow = run_if(machine, statement);
		break;
	case BC_WHILE:
	case BC_FOR:
		flow = run_loop(machine, statement);
		break;
	case BC_BREAK:
		flow = RUN_BREAK;
		break;
	case BC_CONTINUE:
		flow = RUN_CONTINUE;
		break;
	case BC_RETURN:
		flow = run_return(machine, statement);
		break;
	default:
		report(machine, statement, "internal error");
		flow = RUN_ERROR;
		break;
	}
	machine->nesting--;
	return flow;
}

/* An expression statement: its value, written when the statement writes. */
static enum run_flow
run_value(
	struct bc_machine *machine,
	const struct bc_node *statement)
{
	struct bc_decimal value;
	int status;

	/* The value of the expression under it. */
	bc_decimal_init(&value);
	status = evaluate(machine, statement->left, &value);
	if (status == 0 && statement->kind == BC_PRINT)
		status = print_value(machine, statement, &value);
	bc_decimal_free(&value);
	if (status != 0)
		return RUN_ERROR;

	/* Succeeded. */
	return RUN_NEXT;
}

/* if: the statement, or the else one, by the condition. */
static enum run_flow
run_if(
	struct bc_machine *machine,
	const struct bc_node *statement)
{
	enum run_flow flow;
	int holds;
	int status;

	/* The condition. */
	status = test_condition(machine, statement->left, &holds);
	if (status != 0)
		return RUN_ERROR;

	/* The statement it chooses, if there is one. */
	flow = RUN_NEXT;
	if (holds)
		flow = run_statement(machine, statement->body);
	else if (statement->extra != NULL)
		flow = run_statement(machine, statement->extra);
	return flow;
}

/*
 * while and for.  for runs its first part, then tests, runs the statement and
 * steps, round after round; an absent condition holds.
 */
static enum run_flow
run_loop(
	struct bc_machine *machine,
	const struct bc_node *statement)
{
	const struct bc_node *condition;
	enum run_flow flow;
	int holds;
	int status;

	/* What comes before the first round. */
	condition = statement->left;
	if (statement->kind == BC_FOR) {
		status = evaluate_and_drop(machine, statement->left);
		if (status != 0)
			return RUN_ERROR;
		condition = statement->right;
	}

	/* Each round. */
	for (;;) {
		holds = 1;
		if (condition != NULL) {
			status = test_condition(machine, condition, &holds);
			if (status != 0)
				return RUN_ERROR;
		}
		if (!holds)
			break;
		flow = run_statement(machine, statement->body);
		if (flow == RUN_BREAK)
			break;
		if (flow == RUN_RETURN || flow == RUN_ERROR)
			return flow;

		/* for steps before the next test, after continue too. */
		if (statement->kind == BC_FOR) {
			status = evaluate_and_drop(machine, statement->extra);
			if (status != 0)
				return RUN_ERROR;
		}
	}

	/* Succeeded: out of the loop. */
	return RUN_NEXT;
}

/* Whether a condition holds: its value is not zero. */
static int
test_condition(
	struct bc_machine *machine,
	const struct bc_node *condition,
	int *holds)
{
	struct bc_decimal value;
	int status;
	int zero;

	/* The value. */
	bc_decimal_init(&value);
	status = evaluate(machine, condition, &value);
	if (status != 0) {
		bc_decimal_free(&value);
		return -1;
	}
	zero = bc_decimal_is_zero(&value);
	bc_decimal_free(&value);

	/* Succeeded. */
	*holds = !zero;
	return 0;
}

/* Evaluates a part of for, which may be absent, and drops its value. */
static int
evaluate_and_drop(
	struct bc_machine *machine,
	const struct bc_node *expression)
{
	struct bc_decimal value;
	int status;

	/* Nothing to do without one. */
	if (expression == NULL)
		return 0;
	bc_decimal_init(&value);
	status = evaluate(machine, expression, &value);
	bc_decimal_free(&value);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* return: the value, or zero, kept for the call that ends. */
static enum run_flow
run_return(
	struct bc_machine *machine,
	const struct bc_node *statement)
{
	struct bc_decimal value;
	int status;

	/* The value, computed before the one kept is replaced. */
	bc_decimal_init(&value);
	if (statement->left != NULL) {
		status = evaluate(machine, statement->left, &value);
		if (status != 0) {
			bc_decimal_free(&value);
			return RUN_ERROR;
		}
	}
	bc_decimal_free(&machine->returned);
	machine->returned = value;

	/* Succeeded: out of the function. */
	return RUN_RETURN;
}

/* Keeps a function, in place of an earlier one of its name. */
static void
define_function(
	struct bc_machine *machine,
	struct bc_function *function)
{
	struct bc_function **link;
	struct bc_function *earlier;
	int compare;

	/* The earlier one of the name goes. */
	for (link = &machine->functions; *link != NULL; link = &(*link)->next) {
		compare = strcmp((*link)->name, function->name);
		if (compare == 0) {
			earlier = *link;
			*link = earlier->next;
			bc_function_free(earlier);
			break;
		}
	}

	/* The new one takes its place in the list. */
	function->library = machine->library;
	function->next = machine->functions;
	machine->functions = function;
}

/* The function of a name, or NULL. */
static const struct bc_function *
find_function(
	const struct bc_machine *machine,
	const char *name)
{
	const struct bc_function *function;
	int compare;

	/* The one of that name. */
	for (function = machine->functions; function != NULL; function = function->next) {
		compare = strcmp(function->name, name);
		if (compare == 0)
			break;
	}
	return function;
}

/*
 * A call: the arguments, then each parameter and auto bound over its name,
 * the body run, and the names given back.  result is zero with nothing held.
 */
static int
call_function(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *result)
{
	const struct bc_function *function;
	struct run_local *locals;
	enum run_flow flow;
	size_t index;
	size_t bound;
	unsigned ibase;
	int status;

	/* The function and what it takes. */
	function = find_function(machine, node->text);
	if (function == NULL) {
		report(machine, node, "function not defined");
		return -1;
	}
	status = check_arguments(machine, node, function);
	if (status != 0)
		return -1;
	if (machine->depth >= RUN_DEPTH_MAXIMUM || machine->nesting >= RUN_NESTING_MAXIMUM) {
		report(machine, node, "too many nested calls");
		return -1;
	}

	/* Every argument before any name changes; autos are zero. */
	locals = calloc(function->local_count + 1U, sizeof(*locals));
	if (locals == NULL) {
		report(machine, node, "out of memory");
		return -1;
	}
	for (index = 0; index < function->local_count; index++) {
		bc_decimal_init(&locals[index].value);
		bc_array_init(&locals[index].array);
	}
	status = pass_arguments(machine, node, locals);

	/* The names take the new values. */
	bound = 0;
	while (status == 0 && bound < function->local_count) {
		status = swap_local(machine, &function->local[bound], &locals[bound]);
		if (status == 0)
			bound++;
		else
			report(machine, node, "out of memory");
	}

	/* The body; the numbers of a library one are in base 10. */
	flow = RUN_ERROR;
	if (status == 0) {
		ibase = machine->ibase;
		if (function->library)
			machine->ibase = 10;
		machine->depth++;
		flow = run_statement(machine, function->body);
		machine->depth--;
		if (function->library)
			machine->ibase = ibase;
	}

	/* The names get their values back, the last bound first. */
	while (bound != 0) {
		bound--;
		swap_local(machine, &function->local[bound], &locals[bound]);
	}
	for (index = 0; index < function->local_count; index++) {
		bc_decimal_free(&locals[index].value);
		bc_array_free(&locals[index].array);
	}
	free(locals);
	if (flow == RUN_ERROR)
		return -1;

	/* Succeeded: what was returned, or zero at the end of the body. */
	if (flow == RUN_RETURN) {
		bc_decimal_free(result);
		*result = machine->returned;
		bc_decimal_init(&machine->returned);
	}
	return 0;
}

/* The count of the arguments, and arrays where arrays are wanted. */
static int
check_arguments(
	struct bc_machine *machine,
	const struct bc_node *node,
	const struct bc_function *function)
{
	const struct bc_node *argument;
	size_t count;
	int array;

	/* Each argument against its parameter. */
	count = 0;
	for (argument = node->left; argument != NULL; argument = argument->next) {
		if (count >= function->parameter_count)
			break;
		array = argument->kind == BC_ARRAY;
		if (array != function->local[count].array) {
			report(machine, node, "wrong kind of argument");
			return -1;
		}
		count++;
	}
	if (argument != NULL || count != function->parameter_count) {
		report(machine, node, "wrong number of arguments");
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* The values of the arguments: numbers, and copies of whole arrays. */
static int
pass_arguments(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct run_local *locals)
{
	const struct bc_node *argument;
	struct bc_array *array;
	size_t index;
	int status;

	/* In order, from the left. */
	index = 0;
	for (argument = node->left; argument != NULL; argument = argument->next) {
		if (argument->kind == BC_ARRAY) {
			array = find_array(machine, argument->text, 0);
			status = 0;
			if (array != NULL)
				status = bc_array_copy(&locals[index].array, array);
			if (status != 0)
				report_errno(machine, argument);
		} else {
			status = evaluate(machine, argument, &locals[index].value);
		}
		if (status != 0)
			return -1;
		index++;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Exchanges what a name holds with what local holds.  The first exchange may
 * make the name, and fail without memory; the one that gives it back cannot.
 */
static int
swap_local(
	struct bc_machine *machine,
	const struct bc_name *name,
	struct run_local *local)
{
	struct bc_variable *variable;
	struct bc_array *array;
	struct bc_decimal value;
	struct bc_array elements;

	/* An array, or a variable. */
	if (name->array) {
		array = find_array(machine, name->name, 1);
		if (array == NULL)
			return -1;
		elements = *array;
		*array = local->array;
		local->array = elements;
	} else {
		variable = find_variable(machine, name->name, 1);
		if (variable == NULL)
			return -1;
		value = variable->value;
		variable->value = local->value;
		local->value = value;
	}

	/* Succeeded. */
	return 0;
}

/* Evaluates a node into result, which is zero with nothing held. */
static int
evaluate(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *result)
{
	struct run_target target;
	int binary;
	int status;

	/* By its kind. */
	machine->nesting++;
	switch (node->kind) {
	case BC_NUMBER:
		status = bc_decimal_parse(result, node->text, strlen(node->text), machine->ibase);
		if (status != 0)
			report_errno(machine, node);
		break;
	case BC_VARIABLE:
	case BC_SCALE:
	case BC_IBASE:
	case BC_OBASE:
	case BC_ELEMENT:
		status = resolve_target(machine, node, &target);
		if (status == 0)
			status = read_target(machine, &target, result);
		break;
	case BC_NEGATE:
		status = evaluate(machine, node->left, result);
		if (status != 0)
			break;
		status = bc_decimal_negate(result, result);
		if (status != 0)
			report_errno(machine, node);
		break;
	case BC_ASSIGN:
		status = evaluate_assignment(machine, node, result);
		break;
	case BC_PRE_ADJUST:
	case BC_POST_ADJUST:
		status = evaluate_adjust(machine, node, result);
		break;
	case BC_LENGTH:
	case BC_SCALE_OF:
	case BC_SQRT:
		status = evaluate_call_of(machine, node, result);
		break;
	case BC_CALL:
		status = call_function(machine, node, result);
		break;
	default:
		/* A chain of binary operators is walked in a loop. */
		binary = is_binary(node->kind);
		status = -1;
		if (binary)
			status = evaluate_chain(machine, node, result);
		else
			report(machine, node, "internal error");
		break;
	}
	machine->nesting--;
	if (status != 0)
		return -1;

	/* Succeeded: the value. */
	return 0;
}

/*
 * Evaluates the chain of binary operators down the left side of a node: the
 * leftmost operand first, then each operator above it with its right one.
 */
static int
evaluate_chain(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *result)
{
	const struct bc_node **chain;
	const struct bc_node *walk;
	struct bc_decimal right;
	size_t length;
	size_t index;
	int binary;
	int status;

	/* How long the chain is. */
	length = 0;
	walk = node;
	binary = is_binary(walk->kind);
	while (binary) {
		length++;
		walk = walk->left;
		binary = is_binary(walk->kind);
	}

	/* Its operators from the top. */
	chain = malloc(length * sizeof(*chain));
	if (chain == NULL) {
		report(machine, node, "out of memory");
		return -1;
	}
	walk = node;
	for (index = 0; index < length; index++) {
		chain[index] = walk;
		walk = walk->left;
	}

	/* The leftmost operand, then each operator from the lowest. */
	status = evaluate(machine, walk, result);
	bc_decimal_init(&right);
	for (index = length; status == 0 && index != 0; index--) {
		status = evaluate(machine, chain[index - 1U]->right, &right);
		if (status == 0)
			status = apply(machine, chain[index - 1U], chain[index - 1U]->kind, result, &right);
		bc_decimal_free(&right);
	}
	free(chain);
	if (status != 0)
		return -1;

	/* Succeeded: the value. */
	return 0;
}

/* Replaces result with result operation right. */
static int
apply(
	struct bc_machine *machine,
	const struct bc_node *node,
	enum bc_node_kind operation,
	struct bc_decimal *result,
	const struct bc_decimal *right)
{
	int relation;
	int status;

	/* A relation is 1 or 0. */
	relation = is_relation(operation);
	if (relation) {
		status = compare_values(machine, node, operation, result, right);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The arithmetic, at the scale now in force. */
	status = -1;
	errno = 0;
	switch (operation) {
	case BC_ADD:
		status = bc_decimal_add(result, result, right);
		break;
	case BC_SUBTRACT:
		status = bc_decimal_subtract(result, result, right);
		break;
	case BC_MULTIPLY:
		status = bc_decimal_multiply(result, result, right, machine->scale);
		break;
	case BC_DIVIDE:
		status = bc_decimal_divide(result, result, right, machine->scale);
		break;
	case BC_REMAINDER:
		status = bc_decimal_remainder(result, result, right, machine->scale);
		break;
	case BC_POWER:
		status = bc_decimal_power(result, result, right, machine->scale);
		break;
	default:
		errno = EINVAL;
		break;
	}

	/* The domain of these operations excludes only a zero divisor. */
	if (status != 0) {
		if (errno == EDOM)
			report(machine, node, "divide by zero");
		else
			report_errno(machine, node);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Replaces result with 1 when result relation right holds, and else 0. */
static int
compare_values(
	struct bc_machine *machine,
	const struct bc_node *node,
	enum bc_node_kind operation,
	struct bc_decimal *result,
	const struct bc_decimal *right)
{
	int order;
	int holds;
	int status;

	/* The order of the two. */
	status = bc_decimal_compare(result, right, &order);
	if (status != 0) {
		report_errno(machine, node);
		return -1;
	}

	/* Whether the relation holds of it. */
	holds = 0;
	switch (operation) {
	case BC_LESS:
		holds = order < 0;
		break;
	case BC_LESS_EQUAL:
		holds = order <= 0;
		break;
	case BC_GREATER:
		holds = order > 0;
		break;
	case BC_GREATER_EQUAL:
		holds = order >= 0;
		break;
	case BC_EQUAL:
		holds = order == 0;
		break;
	case BC_NOT_EQUAL:
		holds = order != 0;
		break;
	default:
		break;
	}
	status = bc_decimal_from_long(result, holds);
	if (status != 0) {
		report_errno(machine, node);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * = and op=: the value stored is the value of the assignment.  The index of an
 * element is evaluated once, first; op= takes the value the target has before
 * the right side is evaluated, as bc of other systems does.
 */
static int
evaluate_assignment(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *result)
{
	struct run_target target;
	struct bc_decimal value;
	int status;

	/* Where the value goes. */
	status = resolve_target(machine, node->left, &target);
	if (status != 0)
		return -1;

	/* op= starts from the value it has. */
	if (node->operation != BC_ASSIGN) {
		status = read_target(machine, &target, result);
		if (status != 0)
			return -1;
	}

	/* The value on the right. */
	bc_decimal_init(&value);
	status = evaluate(machine, node->right, &value);
	if (status != 0) {
		bc_decimal_free(&value);
		return -1;
	}

	/* The operation on the two, or the value on the right alone. */
	if (node->operation != BC_ASSIGN) {
		status = apply(machine, node, node->operation, result, &value);
	} else {
		status = bc_decimal_copy(result, &value);
		if (status != 0)
			report_errno(machine, node);
	}
	bc_decimal_free(&value);
	if (status != 0)
		return -1;

	/* The target takes it, within its range for scale, ibase and obase. */
	status = write_target(machine, &target, result);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* ++ and --: the target changes by one; a postfix one gives the old value. */
static int
evaluate_adjust(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *result)
{
	struct run_target target;
	struct bc_decimal one;
	struct bc_decimal changed;
	int status;

	/* The value it has, and one more or less. */
	status = resolve_target(machine, node->left, &target);
	if (status != 0)
		return -1;
	bc_decimal_init(&one);
	bc_decimal_init(&changed);
	status = read_target(machine, &target, result);
	if (status != 0)
		goto done;
	status = bc_decimal_from_long(&one, 1);
	if (status == 0)
		status = bc_decimal_copy(&changed, result);
	if (status != 0) {
		report_errno(machine, node);
		goto done;
	}
	status = apply(machine, node, node->operation, &changed, &one);
	if (status != 0)
		goto done;
	status = write_target(machine, &target, &changed);
	if (status != 0)
		goto done;

	/* A prefix one gives the new value. */
	if (node->kind == BC_PRE_ADJUST) {
		status = bc_decimal_copy(result, &changed);
		if (status != 0)
			report_errno(machine, node);
	}

done:
	bc_decimal_free(&one);
	bc_decimal_free(&changed);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* length(), scale() and sqrt(). */
static int
evaluate_call_of(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *result)
{
	struct bc_decimal argument;
	size_t length;
	int status;

	/* The argument. */
	bc_decimal_init(&argument);
	status = evaluate(machine, node->left, &argument);
	if (status != 0) {
		bc_decimal_free(&argument);
		return -1;
	}

	/* The function of it. */
	errno = 0;
	if (node->kind == BC_LENGTH) {
		length = 0;
		status = bc_decimal_length(&argument, &length);
		if (status == 0)
			status = bc_decimal_from_long(result, (long)length);
	} else if (node->kind == BC_SCALE_OF) {
		status = bc_decimal_from_long(result, (long)argument.scale);
	} else {
		status = bc_decimal_sqrt(result, &argument, machine->scale);
	}
	bc_decimal_free(&argument);

	/* Only the square root has a domain. */
	if (status != 0) {
		if (errno == EDOM)
			report(machine, node, "square root of a negative number");
		else
			report_errno(machine, node);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Finds the variable or element of a node, the index of an element with it. */
static int
resolve_target(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct run_target *target)
{
	struct bc_decimal value;
	long index;
	int status;

	/* A variable is the node alone. */
	target->node = node;
	target->index = 0;
	if (node->kind != BC_ELEMENT)
		return 0;

	/* The integer part of the index. */
	bc_decimal_init(&value);
	status = evaluate(machine, node->left, &value);
	if (status != 0) {
		bc_decimal_free(&value);
		return -1;
	}
	errno = 0;
	index = -1;
	status = bc_decimal_to_long(&value, &index);
	bc_decimal_free(&value);
	if (status != 0 && errno != ERANGE) {
		report_errno(machine, node);
		return -1;
	}
	if (status != 0 || index < 0 || index >= (long)BC_ARRAY_ELEMENTS) {
		report(machine, node, "array index out of range");
		return -1;
	}

	/* Succeeded. */
	target->index = (size_t)index;
	return 0;
}

/* The value of a target. */
static int
read_target(
	struct bc_machine *machine,
	const struct run_target *target,
	struct bc_decimal *result)
{
	const struct bc_decimal *element;
	struct bc_array *array;
	int status;

	/* A variable. */
	if (target->node->kind != BC_ELEMENT) {
		status = read_variable(machine, target->node, result);
		if (status != 0)
			return -1;
		return 0;
	}

	/* An element never assigned is zero. */
	array = find_array(machine, target->node->text, 0);
	if (array == NULL)
		return 0;
	element = bc_array_read(array, target->index);
	if (element == NULL)
		return 0;
	status = bc_decimal_copy(result, element);
	if (status != 0) {
		report_errno(machine, target->node);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Gives a target a value. */
static int
write_target(
	struct bc_machine *machine,
	const struct run_target *target,
	struct bc_decimal *value)
{
	struct bc_decimal *element;
	struct bc_array *array;
	int status;

	/* A variable. */
	if (target->node->kind != BC_ELEMENT) {
		status = write_variable(machine, target->node, value);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The element, made when it is past the held ones. */
	array = find_array(machine, target->node->text, 1);
	element = NULL;
	if (array != NULL)
		element = bc_array_element(array, target->index);
	if (element == NULL) {
		report(machine, target->node, "out of memory");
		return -1;
	}
	status = bc_decimal_copy(element, value);
	if (status != 0) {
		report_errno(machine, target->node);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* The value of a variable; one never assigned is zero. */
static int
read_variable(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *result)
{
	struct bc_variable *variable;
	int status;

	/* The variables with a meaning, then the named ones. */
	if (node->kind == BC_SCALE) {
		status = bc_decimal_from_long(result, (long)machine->scale);
	} else if (node->kind == BC_IBASE) {
		status = bc_decimal_from_long(result, (long)machine->ibase);
	} else if (node->kind == BC_OBASE) {
		status = bc_decimal_from_long(result, (long)machine->obase);
	} else {
		variable = find_variable(machine, node->text, 0);
		if (variable == NULL)
			return 0;
		status = bc_decimal_copy(result, &variable->value);
	}
	if (status != 0) {
		report_errno(machine, node);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Gives a variable a value, which comes back as what it took. */
static int
write_variable(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *value)
{
	struct bc_variable *variable;
	int status;

	/* scale, ibase and obase keep within their ranges. */
	if (node->kind != BC_VARIABLE) {
		status = set_special(machine, node, value);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A named variable takes the value as it is. */
	variable = find_variable(machine, node->text, 1);
	if (variable == NULL) {
		report(machine, node, "out of memory");
		return -1;
	}
	status = bc_decimal_copy(&variable->value, value);
	if (status != 0) {
		report_errno(machine, node);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Sets scale (0 to INT_MAX), ibase (2 to 16) or obase (2 to 100), from the
 * integer part of the value; one out of range is reported and takes the
 * nearest end.
 */
static int
set_special(
	struct bc_machine *machine,
	const struct bc_node *node,
	struct bc_decimal *value)
{
	const char *name;
	long wanted;
	long lowest;
	long highest;
	long taken;
	int status;

	/* The name and the range. */
	name = "scale";
	lowest = 0;
	highest = INT_MAX;
	if (node->kind == BC_IBASE) {
		name = "ibase";
		lowest = 2;
		highest = RUN_IBASE_MAXIMUM;
	} else if (node->kind == BC_OBASE) {
		name = "obase";
		lowest = 2;
		highest = RUN_OBASE_MAXIMUM;
	}

	/* The integer part; one too large for a long goes past the end it is beyond. */
	wanted = 0;
	errno = 0;
	status = bc_decimal_to_long(value, &wanted);
	if (status != 0) {
		if (errno != ERANGE) {
			report_errno(machine, node);
			return -1;
		}
		wanted = LONG_MAX;
		if (value->value.sign < 0)
			wanted = LONG_MIN;
	}

	/* Out of range takes the nearest end. */
	taken = wanted;
	if (taken < lowest)
		taken = lowest;
	if (taken > highest)
		taken = highest;
	if (taken != wanted) {
		fflush(stdout);
		fprintf(stderr, "bc: %s:%u: %s out of range, set to %ld\n", machine->source, node->line, name, taken);
	}

	/* The variable takes it, and so does the value. */
	if (node->kind == BC_SCALE)
		machine->scale = (size_t)taken;
	else if (node->kind == BC_IBASE)
		machine->ibase = (unsigned)taken;
	else
		machine->obase = (unsigned)taken;
	status = bc_decimal_from_long(value, taken);
	if (status != 0) {
		report_errno(machine, node);
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Finds a variable by name, making it when asked; NULL when there is none. */
static struct bc_variable *
find_variable(
	struct bc_machine *machine,
	const char *name,
	int create)
{
	struct bc_variable *variables;
	struct bc_variable *variable;
	size_t capacity;
	size_t index;
	char *copy;
	int compare;

	/* The one of that name. */
	for (index = 0; index < machine->count; index++) {
		compare = strcmp(machine->variables[index].name, name);
		if (compare == 0)
			return &machine->variables[index];
	}
	if (!create)
		return NULL;

	/* Room for one more. */
	if (machine->count == machine->capacity) {
		capacity = machine->capacity * 2U + 16U;
		variables = realloc(machine->variables, capacity * sizeof(*variables));
		if (variables == NULL)
			return NULL;
		machine->variables = variables;
		machine->capacity = capacity;
	}
	copy = strdup(name);
	if (copy == NULL)
		return NULL;

	/* Succeeded: a new one, zero. */
	variable = &machine->variables[machine->count];
	variable->name = copy;
	bc_decimal_init(&variable->value);
	machine->count++;
	return variable;
}

/* Finds an array by name, making it when asked; NULL when there is none. */
static struct bc_array *
find_array(
	struct bc_machine *machine,
	const char *name,
	int create)
{
	struct bc_named_array *arrays;
	struct bc_named_array *named;
	size_t capacity;
	size_t index;
	char *copy;
	int compare;

	/* The one of that name. */
	for (index = 0; index < machine->array_count; index++) {
		compare = strcmp(machine->arrays[index].name, name);
		if (compare == 0)
			return &machine->arrays[index].array;
	}
	if (!create)
		return NULL;

	/* Room for one more. */
	if (machine->array_count == machine->array_capacity) {
		capacity = machine->array_capacity * 2U + 8U;
		arrays = realloc(machine->arrays, capacity * sizeof(*arrays));
		if (arrays == NULL)
			return NULL;
		machine->arrays = arrays;
		machine->array_capacity = capacity;
	}
	copy = strdup(name);
	if (copy == NULL)
		return NULL;

	/* Succeeded: a new one, empty. */
	named = &machine->arrays[machine->array_count];
	named->name = copy;
	bc_array_init(&named->array);
	machine->array_count++;
	return &named->array;
}

/* Writes a value and the newline after it. */
static int
print_value(
	struct bc_machine *machine,
	const struct bc_node *node,
	const struct bc_decimal *value)
{
	char *text;

	/* In obase. */
	text = bc_decimal_format(value, machine->obase);
	if (text == NULL) {
		report_errno(machine, node);
		return -1;
	}
	print_text(machine, text);
	free(text);
	putchar('\n');
	machine->column = 0;

	/* Out before the next line is read. */
	fflush(stdout);

	/* Succeeded. */
	return 0;
}

/* Writes a string as it is; a newline in it starts the columns again. */
static void
print_string(
	struct bc_machine *machine,
	const char *text)
{
	/* The same folding as a number. */
	print_text(machine, text);
	fflush(stdout);
}

/* Writes text, breaking a line that would go past its columns. */
static void
print_text(
	struct bc_machine *machine,
	const char *text)
{
	size_t index;

	/*
	 * Each character, a backslash and newline before one past the end.  A
	 * newline of the text is never preceded by them.
	 */
	for (index = 0; text[index] != '\0'; index++) {
		if (machine->column >= OUTPUT_COLUMNS && text[index] != '\n') {
			fputs("\\\n", stdout);
			machine->column = 0;
		}
		putchar((unsigned char)text[index]);
		if (text[index] == '\n')
			machine->column = 0;
		else
			machine->column++;
	}
}

/* Reports why a statement failed, with the line it is on. */
static void
report(
	struct bc_machine *machine,
	const struct bc_node *node,
	const char *message)
{
	/* What was written comes out before the message. */
	fflush(stdout);
	fprintf(stderr, "bc: %s:%u: %s\n", machine->source, node->line, message);
	machine->failed = 1;
}

/* Reports the failure of a calculation from its errno. */
static void
report_errno(
	struct bc_machine *machine,
	const struct bc_node *node)
{
	const char *message;

	/* What the errno of the decimal functions means. */
	message = "invalid number";
	if (errno == ENOMEM)
		message = "out of memory";
	else if (errno == ERANGE || errno == EOVERFLOW)
		message = "number too large";
	report(machine, node, message);
}

/* Returns whether a node is an operator between two operands. */
static int
is_binary(
	enum bc_node_kind kind)
{
	int relation;

	/* The arithmetic and the relations. */
	if (kind >= BC_ADD && kind <= BC_POWER)
		return 1;
	relation = is_relation(kind);
	if (relation)
		return 1;
	return 0;
}

/* Returns whether a node is a relation. */
static int
is_relation(
	enum bc_node_kind kind)
{
	/* The six relations. */
	if (kind >= BC_LESS && kind <= BC_NOT_EQUAL)
		return 1;
	return 0;
}
