/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What OpenGL ES 2 lets a shader do in its loops and subscripts (the GLSL
 * ES 1.00 specification's Appendix A), which WebGL makes the most a web
 * page's shader of 1.00 may do, in both of its versions: no while or do loop, a for loop whose one index counts
 * between constants and is written by the loop's own expression only, and
 * subscripts built of constants and loop indices, but for the uniforms of
 * a vertex shader.  A page's shader that cannot be seen to end, or whose
 * subscripts cannot be seen to be in range, is refused.
 *
 * Statements are walked by calls, as deep as the nesting limit lets them
 * be, their lists and else-if chains in loops; expressions are walked with
 * a stack of the walk's own, which grows, as a chain may be long.
 */

#include "internal.h"

#include <string.h>

/* The room of a walk's stack of nodes before it first grows. */
#define LIMITS_STACK	64U

/*
 * The nodes of an expression still to be read: a stack in the shader's
 * arena, so it goes with the shader and never drops a node.
 */
struct limits_nodes {
	const struct glsl_node **nodes;
	unsigned count;
	unsigned capacity;
};

/*
 * A walk of one function: the indices of the loops around the statement
 * being read, innermost last, and the stacks of the two expression walks
 * (a subscript's walk runs inside the walk that found it).
 */
struct limits_walk {
	struct glsl_shader *shader;
	const struct glsl_symbol *indices[GLSL_WEBGL_NESTING];
	unsigned depth;
	struct limits_nodes expression;
	struct limits_nodes subscript;
};

static void limits_statements(struct limits_walk *walk, const struct glsl_node *first);
static void limits_statement(struct limits_walk *walk, const struct glsl_node *node);
static void limits_declaration(struct limits_walk *walk, const struct glsl_node *node);
static void limits_if(struct limits_walk *walk, const struct glsl_node *node);
static void limits_for(struct limits_walk *walk, const struct glsl_node *node);
static const struct glsl_symbol *limits_loop_index(const struct glsl_node *init);
static void limits_condition(struct limits_walk *walk, const struct glsl_node *condition, const struct glsl_symbol *index);
static void limits_step(struct limits_walk *walk, const struct glsl_node *step, const struct glsl_symbol *index);
static void limits_expression(struct limits_walk *walk, const struct glsl_node *expression);
static void limits_call(struct limits_walk *walk, const struct glsl_node *node);
static void limits_write(struct limits_walk *walk, const struct glsl_node *target);
static void limits_subscript(struct limits_walk *walk, const struct glsl_node *node);
static int limits_uniform_base(const struct glsl_node *node);
static int limits_constant_index(struct limits_walk *walk, const struct glsl_node *expression);
static int limits_is_index(const struct limits_walk *walk, const struct glsl_symbol *symbol);
static void limits_push(struct limits_walk *walk, struct limits_nodes *stack, const struct glsl_node *node);
static void limits_push_children(struct limits_walk *walk, struct limits_nodes *stack, const struct glsl_node *node);

/*
 * Holds a function's body to Appendix A's loops and subscripts, reporting
 * every place that leaves them.  Only a web page's shader of GLSL ES 1.00
 * is held to them, in a context of either WebGL version.
 */
void
glsl_limits_function(
	struct glsl_shader *shader,
	struct glsl_function *function)
{
	struct limits_walk walk;

	/* A web page's 1.00 shaders only (its 3.00 es shaders may loop as they like). */
	if (shader->webgl == 0U || shader->version != GLSL_VERSION_ES100)
		return;

	/* The body's statements, inside no loop. */
	memset(&walk, 0, sizeof(walk));
	walk.shader = shader;
	limits_statements(&walk, function->body->child[0]);
}

/*
 * Holds an expression outside every function (a global's initializer) to
 * Appendix A's subscripts, with no loop around it, reporting every place
 * that leaves them.  Only a web page's shader of GLSL ES 1.00 is held to
 * them.
 */
void
glsl_limits_expression(
	struct glsl_shader *shader,
	const struct glsl_node *expression)
{
	struct limits_walk walk;

	/* A web page's 1.00 shaders only. */
	if (shader->webgl == 0U || shader->version != GLSL_VERSION_ES100)
		return;

	/* The expression, inside no loop. */
	memset(&walk, 0, sizeof(walk));
	walk.shader = shader;
	limits_expression(&walk, expression);
}

/* Walks a list of statements. */
static void
limits_statements(
	struct limits_walk *walk,
	const struct glsl_node *first)
{
	const struct glsl_node *node;

	/* Each statement of the list. */
	for (node = first; node != NULL; node = node->next)
		limits_statement(walk, node);
}

/* Walks one statement. */
static void
limits_statement(
	struct limits_walk *walk,
	const struct glsl_node *node)
{
	/* A missing statement (an else that is not there) holds nothing. */
	if (node == NULL)
		return;

	/* The kinds of statements. */
	switch (node->kind) {
	case GLSL_N_BLOCK:
		limits_statements(walk, node->child[0]);
		break;
	case GLSL_N_DECLARATION:
		limits_declaration(walk, node);
		break;
	case GLSL_N_EXPRESSION:
	case GLSL_N_RETURN:
	case GLSL_N_CASE:
		limits_expression(walk, node->child[0]);
		break;
	case GLSL_N_IF:
		limits_if(walk, node);
		break;
	case GLSL_N_FOR:
		limits_for(walk, node);
		break;
	case GLSL_N_WHILE:
		glsl_error(walk->shader, node->line, "a WebGL shader of 1.00 cannot use 'while' loops");
		limits_expression(walk, node->child[0]);
		limits_statement(walk, node->child[1]);
		break;
	case GLSL_N_DO:
		glsl_error(walk->shader, node->line, "a WebGL shader of 1.00 cannot use 'do' loops");
		limits_statement(walk, node->child[0]);
		limits_expression(walk, node->child[1]);
		break;
	case GLSL_N_SWITCH:
		limits_expression(walk, node->child[0]);
		limits_statement(walk, node->child[1]);
		break;
	default:
		break;
	}
}

/* Walks the sizes and initializers of a declaration's variables. */
static void
limits_declaration(
	struct limits_walk *walk,
	const struct glsl_node *node)
{
	const struct glsl_node *variable;

	/* Each variable declared (a struct's definition alone declares none). */
	for (variable = node->child[1]; variable != NULL; variable = variable->next) {
		limits_expression(walk, variable->child[0]);
		limits_expression(walk, variable->child[1]);
	}
}

/* Walks an if statement, an else-if chain link by link in one loop. */
static void
limits_if(
	struct limits_walk *walk,
	const struct glsl_node *node)
{
	const struct glsl_node *other;

	/* Each link's condition and branch; an else branch that is another if is the next link. */
	for (;;) {
		limits_expression(walk, node->child[0]);
		limits_statement(walk, node->child[1]);
		other = node->child[2];
		if (other == NULL || other->kind != GLSL_N_IF)
			break;
		node = other;
	}

	/* The last else branch. */
	limits_statement(walk, other);
}

/*
 * Walks a for loop: its head is the form Appendix A gives, and its index
 * is not written in its body.
 */
static void
limits_for(
	struct limits_walk *walk,
	const struct glsl_node *node)
{
	const struct glsl_node *init;
	const struct glsl_symbol *index;

	/* The head's own expressions may not write an outer loop's index either. */
	init = node->child[0];
	if (init != NULL && init->kind == GLSL_N_DECLARATION)
		limits_declaration(walk, init);
	else if (init != NULL)
		limits_expression(walk, init->child[0]);
	limits_expression(walk, node->child[1]);
	limits_expression(walk, node->child[2]);

	/* All three parts of the head, then the form of each. */
	index = limits_loop_index(init);
	if (init == NULL || node->child[1] == NULL || node->child[2] == NULL) {
		glsl_error(walk->shader, node->line, "a for loop needs its declaration, its condition and its expression");
	} else if (index == NULL) {
		glsl_error(walk->shader, node->line, "a for loop declares one int or float index that starts at a constant expression");
	} else {
		limits_condition(walk, node->child[1], index);
		limits_step(walk, node->child[2], index);
	}

	/* A loop without an index adds none to the body's. */
	if (index == NULL) {
		limits_statement(walk, node->child[3]);
		return;
	}

	/* The parser bounds the nesting, so the stack holds every loop around. */
	if (walk->depth == GLSL_WEBGL_NESTING)
		glsl_fatal(walk->shader, node->line, "the shader nests deeper than %u levels", GLSL_WEBGL_NESTING);

	/* The body, with the index among the loops'. */
	walk->indices[walk->depth] = index;
	walk->depth++;
	limits_statement(walk, node->child[3]);
	walk->depth--;
}

/*
 * Returns the loop index a for loop's init declares -- one int or float
 * scalar, with a constant initializer -- or NULL when it declares none.
 */
static const struct glsl_symbol *
limits_loop_index(
	const struct glsl_node *init)
{
	const struct glsl_node *variable;
	const struct glsl_type *type;

	/* A declaration of exactly one variable. */
	if (init == NULL || init->kind != GLSL_N_DECLARATION)
		return NULL;
	variable = init->child[1];
	if (variable == NULL || variable->next != NULL || variable->symbol == NULL)
		return NULL;

	/* An int or a float scalar. */
	type = variable->symbol->type;
	if (type == NULL || type->kind != GLSL_KIND_SCALAR)
		return NULL;
	if (type->base != GLSL_BASE_INT && type->base != GLSL_BASE_FLOAT)
		return NULL;

	/* Starting at a constant expression. */
	if (variable->child[1] == NULL || variable->child[1]->constant == NULL)
		return NULL;

	/* Succeeded: the index. */
	return variable->symbol;
}

/* Refuses a condition that does not compare the index, on its left, with a constant expression. */
static void
limits_condition(
	struct limits_walk *walk,
	const struct glsl_node *condition,
	const struct glsl_symbol *index)
{
	int allowed;

	/* The six comparisons. */
	allowed = 0;
	if (condition->kind == GLSL_N_BINARY) {
		if (condition->op == GLSL_P_GT || condition->op == GLSL_P_GE || condition->op == GLSL_P_LT ||
		    condition->op == GLSL_P_LE || condition->op == GLSL_P_EQ || condition->op == GLSL_P_NE)
			allowed = 1;
	}

	/* The index on the left, a constant expression on the right. */
	if (allowed) {
		if (condition->child[0]->kind != GLSL_N_IDENTIFIER || condition->child[0]->symbol != index)
			allowed = 0;
		else if (condition->child[1]->constant == NULL)
			allowed = 0;
	}

	/* Anything else. */
	if (!allowed)
		glsl_error(walk->shader, condition->line, "a loop's condition compares its index with a constant expression");
}

/* Refuses an expression that does not step the index by '++', '--', '+=' or '-=' of a constant expression. */
static void
limits_step(
	struct limits_walk *walk,
	const struct glsl_node *step,
	const struct glsl_symbol *index)
{
	int allowed;

	/* The increments and decrements (before or after), and the two compound assignments. */
	allowed = 0;
	if (step->kind == GLSL_N_PREINC || step->kind == GLSL_N_PREDEC ||
	    step->kind == GLSL_N_POSTINC || step->kind == GLSL_N_POSTDEC) {
		allowed = 1;
	} else if (step->kind == GLSL_N_ASSIGN) {
		if ((step->op == GLSL_P_ADD_ASSIGN || step->op == GLSL_P_SUB_ASSIGN) && step->child[1]->constant != NULL)
			allowed = 1;
	}

	/* Of the index itself. */
	if (allowed && (step->child[0]->kind != GLSL_N_IDENTIFIER || step->child[0]->symbol != index))
		allowed = 0;

	/* Anything else. */
	if (!allowed)
		glsl_error(walk->shader, step->line, "a loop's expression steps its index by '++', '--', '+=' or '-=' of a constant expression");
}

/* Walks every node of an expression: the writes of a loop's index, and the subscripts. */
static void
limits_expression(
	struct limits_walk *walk,
	const struct glsl_node *expression)
{
	const struct glsl_node *node;

	/* A part of a statement that is not there. */
	if (expression == NULL)
		return;

	/* Each node, then its children, from the walk's stack. */
	walk->expression.count = 0U;
	limits_push(walk, &walk->expression, expression);
	while (walk->expression.count > 0U) {
		walk->expression.count--;
		node = walk->expression.nodes[walk->expression.count];

		/* What this node does to a loop's index, or what it indexes. */
		switch (node->kind) {
		case GLSL_N_ASSIGN:
		case GLSL_N_PREINC:
		case GLSL_N_PREDEC:
		case GLSL_N_POSTINC:
		case GLSL_N_POSTDEC:
			limits_write(walk, node->child[0]);
			break;
		case GLSL_N_CALL:
			limits_call(walk, node);
			break;
		case GLSL_N_INDEX:
			limits_subscript(walk, node);
			break;
		default:
			break;
		}

		/* The nodes under it. */
		limits_push_children(walk, &walk->expression, node);
	}
}

/* Holds the arguments a call writes (out and inout parameters) to the rule of writing. */
static void
limits_call(
	struct limits_walk *walk,
	const struct glsl_node *node)
{
	const struct glsl_node *argument;
	unsigned position;
	int writes;

	/* A constructor, or a call that did not resolve, writes nothing. */
	if (node->function == NULL && node->builtin == NULL)
		return;

	/* Each argument. */
	position = 0U;
	for (argument = node->child[1]; argument != NULL; argument = argument->next) {
		writes = 0;
		if (node->function != NULL) {
			if (position < node->function->parameter_count &&
			    node->function->parameters[position]->storage != GLSL_STORAGE_IN)
				writes = 1;
		} else {
			writes = glsl_builtin_writes(node->builtin, position);
		}

		/* The variable the argument names is written. */
		if (writes)
			limits_write(walk, argument);
		position++;
	}
}

/* Refuses a write of the index of a loop around the place it is written. */
static void
limits_write(
	struct limits_walk *walk,
	const struct glsl_node *target)
{
	int index;

	/* Down the members, elements and swizzles to the variable. */
	while (target != NULL && (target->kind == GLSL_N_FIELD || target->kind == GLSL_N_INDEX))
		target = target->child[0];
	if (target == NULL || target->kind != GLSL_N_IDENTIFIER)
		return;

	/* A loop's index. */
	index = limits_is_index(walk, target->symbol);
	if (index)
		glsl_error(walk->shader, target->line, "the index of a loop cannot be written in the loop ('%s')", target->symbol->name);
}

/*
 * Refuses a subscript that is not built of constants and loop indices.  A
 * vertex shader's uniforms, samplers apart, may be indexed by any integer.
 */
static void
limits_subscript(
	struct limits_walk *walk,
	const struct glsl_node *node)
{
	const struct glsl_node *index;
	int uniform;
	int sampler;
	int constant;

	/* A subscript that already had an error is not judged again. */
	index = node->child[1];
	if (node->type == NULL || node->type->kind == GLSL_KIND_ERROR)
		return;
	if (index->type == NULL || index->type->kind == GLSL_KIND_ERROR)
		return;

	/* A vertex shader's uniform, whose elements are not samplers. */
	if (walk->shader->stage == GLSL_STAGE_VERTEX) {
		uniform = limits_uniform_base(node);
		sampler = glsl_type_contains_sampler(node->type);
		if (uniform && !sampler)
			return;
	}

	/* Otherwise a constant-index expression. */
	constant = limits_constant_index(walk, index);
	if (!constant)
		glsl_error(walk->shader, node->line, "a subscript is built of constants and loop indices only");
}

/* Reports whether a subscript indexes (a part of) a uniform. */
static int
limits_uniform_base(
	const struct glsl_node *node)
{
	/* Down the members, elements and swizzles to the variable. */
	while (node != NULL && (node->kind == GLSL_N_FIELD || node->kind == GLSL_N_INDEX))
		node = node->child[0];

	/* A uniform of the default block. */
	if (node == NULL || node->kind != GLSL_N_IDENTIFIER || node->symbol == NULL)
		return 0;
	if (node->symbol->where != GLSL_VAR_UNIFORM)
		return 0;

	/* Succeeded: a uniform's part. */
	return 1;
}

/*
 * Reports whether an expression is a constant-index expression: constants,
 * loop indices, and what operators, constructors and built-in functions
 * make of them.
 */
static int
limits_constant_index(
	struct limits_walk *walk,
	const struct glsl_node *expression)
{
	const struct glsl_node *node;
	const struct glsl_node *argument;
	int index;

	/* Each node whose value is not already constant. */
	walk->subscript.count = 0U;
	limits_push(walk, &walk->subscript, expression);
	while (walk->subscript.count > 0U) {
		walk->subscript.count--;
		node = walk->subscript.nodes[walk->subscript.count];
		if (node->constant != NULL)
			continue;

		/* The leaves must be loop indices; the rest combine their operands. */
		switch (node->kind) {
		case GLSL_N_IDENTIFIER:
			index = limits_is_index(walk, node->symbol);
			if (!index)
				return 0;
			break;
		case GLSL_N_UNARY:
		case GLSL_N_BINARY:
		case GLSL_N_TERNARY:
		case GLSL_N_COMMA:
		case GLSL_N_FIELD:
		case GLSL_N_INDEX:
		case GLSL_N_CONVERT:
			limits_push_children(walk, &walk->subscript, node);
			break;
		case GLSL_N_CALL:
			/* A constructor's or a built-in's arguments; a user function is not allowed. */
			if ((node->flags & GLSL_NODE_CONSTRUCTOR) == 0U && node->builtin == NULL)
				return 0;
			for (argument = node->child[1]; argument != NULL; argument = argument->next)
				limits_push(walk, &walk->subscript, argument);
			break;
		default:
			return 0;
		}
	}

	/* Succeeded: only constants and loop indices. */
	return 1;
}

/* Reports whether a variable is the index of a loop around the place read. */
static int
limits_is_index(
	const struct limits_walk *walk,
	const struct glsl_symbol *symbol)
{
	unsigned index;

	/* A node that did not resolve names no index. */
	if (symbol == NULL)
		return 0;

	/* The loops' indices. */
	for (index = 0U; index < walk->depth; index++) {
		if (walk->indices[index] == symbol)
			return 1;
	}

	/* Not one of them. */
	return 0;
}

/* Puts a node on a walk's stack, which grows when it is full. */
static void
limits_push(
	struct limits_walk *walk,
	struct limits_nodes *stack,
	const struct glsl_node *node)
{
	const struct glsl_node **grown;
	unsigned capacity;

	/* A larger stack in the arena; the arena does not return on failure. */
	if (stack->count == stack->capacity) {
		capacity = stack->capacity * 2U;
		if (capacity == 0U)
			capacity = LIMITS_STACK;
		grown = glsl_alloc(&walk->shader->arena, (size_t)capacity * sizeof(*grown));
		if (stack->count != 0U)
			memcpy(grown, stack->nodes, (size_t)stack->count * sizeof(*grown));
		stack->nodes = grown;
		stack->capacity = capacity;
	}

	/* The node on top. */
	stack->nodes[stack->count] = node;
	stack->count++;
}

/* Puts a node's children, with the lists they head, on a walk's stack. */
static void
limits_push_children(
	struct limits_walk *walk,
	struct limits_nodes *stack,
	const struct glsl_node *node)
{
	const struct glsl_node *child;
	unsigned index;

	/* Each child and the siblings after it. */
	for (index = 0U; index < 4U; index++) {
		for (child = node->child[index]; child != NULL; child = child->next)
			limits_push(walk, stack, child);
	}
}
