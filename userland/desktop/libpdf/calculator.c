/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PostScript calculator functions of libpdf's reader (ISO 32000-1
 * §7.10.5): a program in braces is read once into a list of steps, and
 * the steps are run on a stack of numbers and booleans.
 *
 * The blocks of if and ifelse become forward jumps, so no step goes back
 * and one run ends after at most as many steps as the program has.  The
 * program comes from the document and is not trusted: its length, its
 * nesting and the stack are bounded.
 */

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

/* The number of steps a program's list holds before it first grows. */
#define CALCULATOR_STEPS_FIRST 64

/* Pi, which C89's math.h does not name; the operators' angles are in degrees. */
#define CALCULATOR_PI 3.14159265358979323846

/* The magnitude at which an operator's result is refused, so no infinity or NaN stays on the stack. */
#define CALCULATOR_RESULT_LIMIT 1e30

/*
 * What one step of a program does.
 */
enum calculator_code {
	CODE_NUMBER,
	CODE_TRUE,
	CODE_FALSE,
	CODE_POP,
	CODE_EXCH,
	CODE_DUP,
	CODE_UNLESS,
	CODE_JUMP,
	CODE_ABS,
	CODE_NEG,
	CODE_CEILING,
	CODE_FLOOR,
	CODE_TRUNCATE,
	CODE_CVI,
	CODE_CVR,
	CODE_ROUND,
	CODE_SQRT,
	CODE_SIN,
	CODE_COS,
	CODE_LN,
	CODE_LOG,
	CODE_NOT,
	CODE_ADD,
	CODE_SUB,
	CODE_MUL,
	CODE_DIV,
	CODE_EXP,
	CODE_ATAN,
	CODE_IDIV,
	CODE_MOD,
	CODE_BITSHIFT,
	CODE_AND,
	CODE_OR,
	CODE_XOR,
	CODE_EQ,
	CODE_NE,
	CODE_GT,
	CODE_GE,
	CODE_LT,
	CODE_LE,
	CODE_COPY,
	CODE_INDEX,
	CODE_ROLL
};

/*
 * One value on the stack: a number, or a boolean whose number is 0 or 1.
 */
struct calculator_value {
	double number;
	int boolean;
};

/*
 * One step of a read program.  A number step carries its number, a jump
 * the step it goes to, and every step how many values it takes and leaves.
 */
struct calculator_step {
	enum calculator_code code;
	double number;
	size_t target;
	int operands;
	int results;
};

/*
 * A read program: its steps in the order they are run, owned by it.
 */
struct pdf_calculator {
	struct calculator_step *steps;
	size_t count;
	size_t capacity;
};

/*
 * One open brace while a program is read: the jump steps before the blocks
 * that closed inside it and still wait for their if or ifelse.
 */
struct calculator_level {
	size_t blocks[2];
	int count;
};

/*
 * One operator written by its name, and how many values it takes and leaves.
 */
struct calculator_operator {
	const char *name;
	enum calculator_code code;
	int operands;
	int results;
};

/* The operators a program names, other than if and ifelse; never changed. */
static const struct calculator_operator calculator_operators[] = {
	{"true", CODE_TRUE, 0, 1},
	{"false", CODE_FALSE, 0, 1},
	{"pop", CODE_POP, 1, 0},
	{"exch", CODE_EXCH, 2, 2},
	{"dup", CODE_DUP, 1, 2},
	{"abs", CODE_ABS, 1, 1},
	{"neg", CODE_NEG, 1, 1},
	{"ceiling", CODE_CEILING, 1, 1},
	{"floor", CODE_FLOOR, 1, 1},
	{"truncate", CODE_TRUNCATE, 1, 1},
	{"cvi", CODE_CVI, 1, 1},
	{"cvr", CODE_CVR, 1, 1},
	{"round", CODE_ROUND, 1, 1},
	{"sqrt", CODE_SQRT, 1, 1},
	{"sin", CODE_SIN, 1, 1},
	{"cos", CODE_COS, 1, 1},
	{"ln", CODE_LN, 1, 1},
	{"log", CODE_LOG, 1, 1},
	{"not", CODE_NOT, 1, 1},
	{"add", CODE_ADD, 2, 1},
	{"sub", CODE_SUB, 2, 1},
	{"mul", CODE_MUL, 2, 1},
	{"div", CODE_DIV, 2, 1},
	{"exp", CODE_EXP, 2, 1},
	{"atan", CODE_ATAN, 2, 1},
	{"idiv", CODE_IDIV, 2, 1},
	{"mod", CODE_MOD, 2, 1},
	{"bitshift", CODE_BITSHIFT, 2, 1},
	{"and", CODE_AND, 2, 1},
	{"or", CODE_OR, 2, 1},
	{"xor", CODE_XOR, 2, 1},
	{"eq", CODE_EQ, 2, 1},
	{"ne", CODE_NE, 2, 1},
	{"gt", CODE_GT, 2, 1},
	{"ge", CODE_GE, 2, 1},
	{"lt", CODE_LT, 2, 1},
	{"le", CODE_LE, 2, 1},
	/* What these three take and leave depends on their counts, which apply_stack() checks. */
	{"copy", CODE_COPY, 1, 0},
	{"index", CODE_INDEX, 1, 0},
	{"roll", CODE_ROLL, 2, 0}
};

static int read_program(struct pdf_lexer *lexer, struct pdf_calculator *program);
static int read_token(struct pdf_lexer *lexer, struct pdf_token *token, unsigned char *brace);
static int read_word(struct pdf_calculator *program, struct calculator_level *level, const struct pdf_token *token);
static int open_block(struct pdf_calculator *program, struct calculator_level *levels, int *depth);
static int close_if(struct pdf_calculator *program, struct calculator_level *level);
static int close_ifelse(struct pdf_calculator *program, struct calculator_level *level);
static int append_step(struct pdf_calculator *program, enum calculator_code code, int operands, int results, double number);
static int run_step(const struct calculator_step *step, struct calculator_value *stack, int *depth, size_t *position);
static int apply_operator(enum calculator_code code, struct calculator_value *stack, int *depth);
static int apply_unary(enum calculator_code code, struct calculator_value *value);
static int apply_not(struct calculator_value *value);
static int apply_arithmetic(enum calculator_code code, struct calculator_value *left, const struct calculator_value *right);
static int apply_integer(enum calculator_code code, const struct calculator_value *left, const struct calculator_value *right, double *number);
static int apply_logic(enum calculator_code code, struct calculator_value *left, const struct calculator_value *right);
static int apply_relation(enum calculator_code code, struct calculator_value *left, const struct calculator_value *right);
static int apply_stack(enum calculator_code code, struct calculator_value *stack, int *depth);
static int store_result(struct calculator_value *value, double number);
static int to_integer(const struct calculator_value *value, long *integer);
static double to_signed(uint32_t bits);

/*
 * Reads a calculator function's program, its text from the opening brace to
 * the matching closing one; what follows that brace is not looked at.
 *
 * Reports PDF_EFORMAT for a text that is no program, ENOTSUP for one with
 * too many steps or braces nested too deeply, and ENOMEM.  On any failure
 * calculator is NULL.  The caller frees the program.
 */
int
pdf_calculator_read(
	const unsigned char *text,
	size_t size,
	struct pdf_calculator **calculator)
{
	struct pdf_calculator *program;
	struct pdf_lexer lexer;
	int error;

	/* Nothing is published until the whole program is read. */
	*calculator = NULL;

	/* Starts the lexer over the text; braces, numbers and keywords need no arena. */
	memset(&lexer, 0, sizeof(lexer));
	lexer.data = text;
	lexer.size = size;

	/* Makes the empty program. */
	program = calloc(1, sizeof(*program));
	if (program == NULL)
		return ENOMEM;

	/* Reads the steps into it. */
	error = read_program(&lexer, program);
	if (error != 0) {
		pdf_calculator_free(program);
		return error;
	}

	/* Succeeded: the caller owns the program. */
	*calculator = program;
	return 0;
}

/* Reports how many steps a read program has. */
size_t
pdf_calculator_steps(
	const struct pdf_calculator *calculator)
{
	/* The count of the list. */
	return calculator->count;
}

/*
 * Runs a program: the inputs are pushed in order, the steps are run, and
 * the top output_count values are given in the order they were pushed;
 * values under them are dropped.
 *
 * Reports EINVAL for a count of inputs or outputs that cannot be, and
 * PDF_EFORMAT when a step lacks its values, overflows the stack or meets a
 * value of the wrong type, or when the outputs are not numbers.  outputs is
 * written only on success.
 */
int
pdf_calculator_run(
	const struct pdf_calculator *calculator,
	const double *inputs,
	int input_count,
	double *outputs,
	int output_count)
{
	struct calculator_value stack[PDF_CALCULATOR_STACK_MAX];
	const struct calculator_step *step;
	size_t position;
	int depth;
	int first;
	int index;
	int error;

	/* Refuses a count of inputs the stack cannot take. */
	if (input_count <= 0 || input_count > PDF_CALCULATOR_STACK_MAX)
		return EINVAL;

	/* Refuses a run that asks for no output. */
	if (output_count < 1)
		return EINVAL;

	/* Pushes the inputs as numbers. */
	depth = input_count;
	for (index = 0; index < input_count; index++) {
		stack[index].number = inputs[index];
		stack[index].boolean = 0;
	}

	/* Runs the steps until the program's end; jumps only go forward. */
	position = 0;
	while (position < calculator->count) {
		step = &calculator->steps[position];
		position++;

		/* Refuses a step the stack has too few values for. */
		if (depth < step->operands)
			return PDF_EFORMAT;

		/* Refuses a step whose values the stack has no room for. */
		if (depth - step->operands + step->results > PDF_CALCULATOR_STACK_MAX)
			return PDF_EFORMAT;

		/* Does what the step says, which moves the depth and may jump. */
		error = run_step(step, stack, &depth, &position);
		if (error != 0)
			return error;
	}

	/* Refuses a program that leaves fewer values than the outputs. */
	if (depth < output_count)
		return PDF_EFORMAT;

	/* Refuses a boolean among the values that are to be the outputs. */
	first = depth - output_count;
	for (index = 0; index < output_count; index++) {
		if (stack[first + index].boolean)
			return PDF_EFORMAT;
	}

	/* Gives the top values, the lowest of them first. */
	for (index = 0; index < output_count; index++)
		outputs[index] = stack[first + index].number;

	/* Succeeded: outputs holds the function's values. */
	return 0;
}

/* Frees a read program; NULL is allowed. */
void
pdf_calculator_free(
	struct pdf_calculator *calculator)
{
	/* Nothing to free. */
	if (calculator == NULL)
		return;

	/* The steps, then the program itself. */
	free(calculator->steps);
	free(calculator);
}

/* Reads the braced program at the lexer's position into the program's steps. */
static int
read_program(
	struct pdf_lexer *lexer,
	struct pdf_calculator *program)
{
	struct calculator_level levels[PDF_CALCULATOR_NESTING_MAX];
	struct pdf_token token;
	unsigned char brace;
	int depth;
	int error;

	/* The program starts with its opening brace. */
	error = read_token(lexer, &token, &brace);
	if (error != 0)
		return error;

	/* Refuses a text that starts with something else. */
	if (brace != '{')
		return PDF_EFORMAT;

	/* Reads token by token until the brace that matches the first. */
	depth = 0;
	levels[0].count = 0;
	for (;;) {
		error = read_token(lexer, &token, &brace);
		if (error != 0)
			return error;

		/* An inner brace opens a block. */
		if (brace == '{') {
			error = open_block(program, levels, &depth);
			if (error != 0)
				return error;
			continue;
		}

		/* A closing brace ends a block, or the whole program. */
		if (brace == '}') {
			/* A block left without its if or ifelse is no program. */
			if (levels[depth].count != 0)
				return PDF_EFORMAT;

			/* The match of the first brace ends the program. */
			if (depth == 0)
				break;
			depth--;
			continue;
		}

		/* A number or an operator's name. */
		error = read_word(program, &levels[depth], &token);
		if (error != 0)
			return error;
	}

	/* Succeeded: the program holds every step. */
	return 0;
}

/*
 * Reads the next token of a program: brace is the brace it is, or 0 when
 * token holds a number or a keyword.  The end of the text is a failure,
 * since a program ends with its closing brace.
 */
static int
read_token(
	struct pdf_lexer *lexer,
	struct pdf_token *token,
	unsigned char *brace)
{
	unsigned char character;
	int error;

	/* Finds the byte the token starts with. */
	pdf_lexer_skip_space(lexer);
	if (lexer->position >= lexer->size)
		return PDF_EFORMAT;
	character = lexer->data[lexer->position];
	*brace = 0;

	/* Takes a brace here, and refuses the delimiters no program holds. */
	switch (character) {
	case '{':
	case '}':
		*brace = character;
		lexer->position++;
		return 0;
	case '/':
	case '(':
	case '<':
	case '[':
	case ']':
	case '>':
	case ')':
		/* A name, a string or an array would also need the lexer's arena. */
		return PDF_EFORMAT;
	default:
		break;
	}

	/* A number or a keyword is read as the rest of the reader reads them. */
	error = pdf_lexer_next(lexer, token);
	if (error != 0)
		return error;

	/* Succeeded: token is the number or the keyword. */
	return 0;
}

/* Adds the step a number or an operator's name stands for, inside one brace. */
static int
read_word(
	struct pdf_calculator *program,
	struct calculator_level *level,
	const struct pdf_token *token)
{
	const struct calculator_operator *entry;
	size_t count;
	size_t index;
	int matches;
	int error;

	/* if takes the one block before it. */
	matches = pdf_token_is_keyword(token, "if");
	if (matches) {
		error = close_if(program, level);
		if (error != 0)
			return error;

		/* Succeeded: the block is run only when the condition holds. */
		return 0;
	}

	/* ifelse takes the two blocks before it. */
	matches = pdf_token_is_keyword(token, "ifelse");
	if (matches) {
		error = close_ifelse(program, level);
		if (error != 0)
			return error;

		/* Succeeded: the condition chooses one of the blocks. */
		return 0;
	}

	/* After a block only another block, if or ifelse may come. */
	if (level->count != 0)
		return PDF_EFORMAT;

	/* A number pushes itself. */
	if (token->type == PDF_TOKEN_INTEGER || token->type == PDF_TOKEN_REAL) {
		error = append_step(program, CODE_NUMBER, 0, 1, token->real);
		if (error != 0)
			return error;

		/* Succeeded: the number is a step. */
		return 0;
	}

	/* Looks the name up among the operators. */
	count = sizeof(calculator_operators) / sizeof(calculator_operators[0]);
	for (index = 0; index < count; index++) {
		entry = &calculator_operators[index];
		matches = pdf_token_is_keyword(token, entry->name);
		if (matches)
			break;
	}

	/* Refuses a name that is no operator. */
	if (index == count)
		return PDF_EFORMAT;

	/* Adds the operator's step. */
	error = append_step(program, entry->code, entry->operands, entry->results, 0.0);
	if (error != 0)
		return error;

	/* Succeeded: the operator is a step. */
	return 0;
}

/*
 * Opens an inner brace: a jump step goes before the block, which if or
 * ifelse fills in when the block has closed.
 */
static int
open_block(
	struct pdf_calculator *program,
	struct calculator_level *levels,
	int *depth)
{
	struct calculator_level *level;
	size_t position;
	int error;

	/* No operator takes a third block. */
	level = &levels[*depth];
	if (level->count == 2)
		return PDF_EFORMAT;

	/* Refuses braces nested deeper than the levels kept. */
	if (*depth + 1 >= PDF_CALCULATOR_NESTING_MAX)
		return ENOTSUP;

	/* Adds the jump and remembers where it is. */
	position = program->count;
	error = append_step(program, CODE_JUMP, 0, 0, 0.0);
	if (error != 0)
		return error;
	level->blocks[level->count] = position;
	level->count++;

	/* Starts the block's own level with no blocks. */
	(*depth)++;
	levels[*depth].count = 0;

	/* Succeeded: the steps that follow belong to the block. */
	return 0;
}

/* Turns the jump before if's block into one taken when the condition is false. */
static int
close_if(
	struct pdf_calculator *program,
	struct calculator_level *level)
{
	struct calculator_step *step;

	/* if has exactly one block. */
	if (level->count != 1)
		return PDF_EFORMAT;

	/* A false condition goes past the block, to the next step to be read. */
	step = &program->steps[level->blocks[0]];
	step->code = CODE_UNLESS;
	step->operands = 1;
	step->results = 0;
	step->target = program->count;

	/* The block is taken. */
	level->count = 0;

	/* Succeeded: the block is conditional. */
	return 0;
}

/*
 * Turns the jumps before ifelse's two blocks into a choice: a false
 * condition goes to the second block, and the first block ends by jumping
 * past the second.
 */
static int
close_ifelse(
	struct pdf_calculator *program,
	struct calculator_level *level)
{
	struct calculator_step *first;
	struct calculator_step *second;

	/* ifelse has exactly two blocks. */
	if (level->count != 2)
		return PDF_EFORMAT;

	/* A false condition goes to the step after the jump that ends the first block. */
	first = &program->steps[level->blocks[0]];
	first->code = CODE_UNLESS;
	first->operands = 1;
	first->results = 0;
	first->target = level->blocks[1] + 1;

	/* The first block ends by going past the second. */
	second = &program->steps[level->blocks[1]];
	second->target = program->count;

	/* The blocks are taken. */
	level->count = 0;

	/* Succeeded: one of the two blocks is run. */
	return 0;
}

/* Appends one step to a program, growing its list; a program too long is refused. */
static int
append_step(
	struct pdf_calculator *program,
	enum calculator_code code,
	int operands,
	int results,
	double number)
{
	struct calculator_step *grown;
	struct calculator_step *step;
	size_t capacity;

	/* Refuses a step past the most a program may have. */
	if (program->count >= PDF_CALCULATOR_STEPS_MAX)
		return ENOTSUP;

	/* Doubles a full list. */
	if (program->count == program->capacity) {
		capacity = CALCULATOR_STEPS_FIRST;
		if (program->capacity != 0)
			capacity = program->capacity * 2;
		grown = realloc(program->steps, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		program->steps = grown;
		program->capacity = capacity;
	}

	/* Writes the step at the end. */
	step = &program->steps[program->count];
	step->code = code;
	step->number = number;
	step->target = 0;
	step->operands = operands;
	step->results = results;
	program->count++;

	/* Succeeded: the step is the program's last. */
	return 0;
}

/*
 * Runs one step whose values the stack has: the depth and, for a jump, the
 * position of the next step are moved as the step says.
 */
static int
run_step(
	const struct calculator_step *step,
	struct calculator_value *stack,
	int *depth,
	size_t *position)
{
	struct calculator_value swapped;
	int top;
	int error;

	/* The number of values the stack holds before the step. */
	top = *depth;

	/* Does what the step says; each case moves the depth itself. */
	switch (step->code) {
	case CODE_NUMBER:
		stack[top].number = step->number;
		stack[top].boolean = 0;
		*depth = top + 1;
		break;
	case CODE_TRUE:
		stack[top].number = 1.0;
		stack[top].boolean = 1;
		*depth = top + 1;
		break;
	case CODE_FALSE:
		stack[top].number = 0.0;
		stack[top].boolean = 1;
		*depth = top + 1;
		break;
	case CODE_POP:
		*depth = top - 1;
		break;
	case CODE_EXCH:
		swapped = stack[top - 1];
		stack[top - 1] = stack[top - 2];
		stack[top - 2] = swapped;
		break;
	case CODE_DUP:
		stack[top] = stack[top - 1];
		*depth = top + 1;
		break;
	case CODE_UNLESS:
		/* Takes the condition, and skips the block when it is false. */
		if (!stack[top - 1].boolean)
			return PDF_EFORMAT;
		*depth = top - 1;

		/* A false condition goes past the block. */
		if (stack[top - 1].number == 0.0)
			*position = step->target;
		break;
	case CODE_JUMP:
		*position = step->target;
		break;
	default:
		/* The operators that compute on the values. */
		error = apply_operator(step->code, stack, depth);
		if (error != 0)
			return error;
		break;
	}

	/* Succeeded: the step is done. */
	return 0;
}

/* Gives an operator's step to the function of its kind, and moves the depth. */
static int
apply_operator(
	enum calculator_code code,
	struct calculator_value *stack,
	int *depth)
{
	int top;
	int error;

	/* The number of values the stack holds before the operator. */
	top = *depth;

	/* A unary operator replaces the top value; a binary one takes two and leaves one. */
	switch (code) {
	case CODE_ABS:
	case CODE_NEG:
	case CODE_CEILING:
	case CODE_FLOOR:
	case CODE_TRUNCATE:
	case CODE_CVI:
	case CODE_CVR:
	case CODE_ROUND:
	case CODE_SQRT:
	case CODE_SIN:
	case CODE_COS:
	case CODE_LN:
	case CODE_LOG:
	case CODE_NOT:
		error = apply_unary(code, &stack[top - 1]);
		break;
	case CODE_ADD:
	case CODE_SUB:
	case CODE_MUL:
	case CODE_DIV:
	case CODE_EXP:
	case CODE_ATAN:
	case CODE_IDIV:
	case CODE_MOD:
	case CODE_BITSHIFT:
		error = apply_arithmetic(code, &stack[top - 2], &stack[top - 1]);
		*depth = top - 1;
		break;
	case CODE_AND:
	case CODE_OR:
	case CODE_XOR:
		error = apply_logic(code, &stack[top - 2], &stack[top - 1]);
		*depth = top - 1;
		break;
	case CODE_EQ:
	case CODE_NE:
	case CODE_GT:
	case CODE_GE:
	case CODE_LT:
	case CODE_LE:
		error = apply_relation(code, &stack[top - 2], &stack[top - 1]);
		*depth = top - 1;
		break;
	case CODE_COPY:
	case CODE_INDEX:
	case CODE_ROLL:
		/* These move the depth by their own counts. */
		error = apply_stack(code, stack, depth);
		break;
	default:
		/* No other step computes. */
		error = PDF_EFORMAT;
		break;
	}

	/* Reports a value the operator cannot take. */
	if (error != 0)
		return error;

	/* Succeeded: the stack holds the operator's result. */
	return 0;
}

/* Replaces one value by a unary operator's result; only not takes a boolean. */
static int
apply_unary(
	enum calculator_code code,
	struct calculator_value *value)
{
	double number;
	double result;
	int error;

	/* not turns a boolean round, and flips the bits of a number. */
	if (code == CODE_NOT) {
		error = apply_not(value);
		if (error != 0)
			return error;

		/* Succeeded: the value is its opposite. */
		return 0;
	}

	/* Arithmetic takes numbers only. */
	if (value->boolean)
		return PDF_EFORMAT;
	number = value->number;

	/*
	 * Computes the result.  The root of a negative number and the
	 * logarithm of one are NaN, and the logarithm of 0 is infinite;
	 * store_result() refuses both.
	 */
	switch (code) {
	case CODE_ABS:
		result = fabs(number);
		break;
	case CODE_NEG:
		result = -number;
		break;
	case CODE_CEILING:
		result = ceil(number);
		break;
	case CODE_FLOOR:
		result = floor(number);
		break;
	case CODE_TRUNCATE:
	case CODE_CVI:
		result = trunc(number);
		break;
	case CODE_CVR:
		result = number;
		break;
	case CODE_ROUND:
		result = floor(number + 0.5);
		break;
	case CODE_SQRT:
		result = sqrt(number);
		break;
	case CODE_SIN:
		result = sin(number * CALCULATOR_PI / 180.0);
		break;
	case CODE_COS:
		result = cos(number * CALCULATOR_PI / 180.0);
		break;
	case CODE_LN:
		result = log(number);
		break;
	case CODE_LOG:
		result = log10(number);
		break;
	default:
		return PDF_EFORMAT;
	}

	/* Puts the result in the value's place. */
	error = store_result(value, result);
	if (error != 0)
		return error;

	/* Succeeded: the value is replaced. */
	return 0;
}

/* Turns a boolean round, or flips the bits of a number taken as a 32-bit integer. */
static int
apply_not(
	struct calculator_value *value)
{
	long integer;
	int error;

	/* A boolean becomes the other one. */
	if (value->boolean) {
		if (value->number == 0.0) {
			value->number = 1.0;
		} else {
			value->number = 0.0;
		}

		/* Succeeded: the boolean is turned round. */
		return 0;
	}

	/* Takes the number as an integer. */
	error = to_integer(value, &integer);
	if (error != 0)
		return error;

	/* Flips every bit of it. */
	value->number = to_signed(~(uint32_t)integer);

	/* Succeeded: the number is flipped. */
	return 0;
}

/* Computes a binary arithmetic operator on two numbers, the result into left. */
static int
apply_arithmetic(
	enum calculator_code code,
	struct calculator_value *left,
	const struct calculator_value *right)
{
	double first;
	double second;
	double result;
	int error;

	/* Arithmetic takes numbers only. */
	if (left->boolean || right->boolean)
		return PDF_EFORMAT;
	first = left->number;
	second = right->number;

	/* Computes the result; left was under right on the stack. */
	switch (code) {
	case CODE_ADD:
		result = first + second;
		break;
	case CODE_SUB:
		result = first - second;
		break;
	case CODE_MUL:
		result = first * second;
		break;
	case CODE_DIV:
		if (second == 0.0)
			return PDF_EFORMAT;
		result = first / second;
		break;
	case CODE_EXP:
		result = pow(first, second);
		break;
	case CODE_ATAN:
		/* The angle of 0 over 0 is not defined. */
		if (first == 0.0 && second == 0.0)
			return PDF_EFORMAT;

		/* The angle in degrees, from 0 up to but not including 360. */
		result = atan2(first, second) * 180.0 / CALCULATOR_PI;
		if (result < 0.0)
			result += 360.0;
		if (result >= 360.0)
			result -= 360.0;
		break;
	case CODE_IDIV:
	case CODE_MOD:
	case CODE_BITSHIFT:
		error = apply_integer(code, left, right, &result);
		if (error != 0)
			return error;
		break;
	default:
		return PDF_EFORMAT;
	}

	/* Puts the result in the lower value's place. */
	error = store_result(left, result);
	if (error != 0)
		return error;

	/* Succeeded: left holds the result. */
	return 0;
}

/* Computes idiv, mod or bitshift, whose two values are taken as 32-bit integers. */
static int
apply_integer(
	enum calculator_code code,
	const struct calculator_value *left,
	const struct calculator_value *right,
	double *number)
{
	long first;
	long second;
	uint32_t bits;
	int error;

	/* Takes the first value as an integer. */
	error = to_integer(left, &first);
	if (error != 0)
		return error;

	/* Takes the second one. */
	error = to_integer(right, &second);
	if (error != 0)
		return error;

	/* A shift moves the bits of the first value by the second. */
	if (code == CODE_BITSHIFT) {
		if (second >= 32 || second <= -32) {
			*number = 0.0;
		} else if (second >= 0) {
			bits = (uint32_t)first << second;
			*number = to_signed(bits);
		} else {
			/* A shift to the right divides by a power of two and rounds down. */
			*number = floor(ldexp((double)first, (int)second));
		}

		/* Succeeded: number is the shifted value. */
		return 0;
	}

	/* A division by 0 has no value. */
	if (second == 0)
		return PDF_EFORMAT;

	/* The widening keeps the most negative value over -1 from overflowing. */
	if (code == CODE_IDIV) {
		*number = (double)((int64_t)first / (int64_t)second);
	} else {
		*number = (double)((int64_t)first % (int64_t)second);
	}

	/* Succeeded: number is the quotient or the remainder. */
	return 0;
}

/* Computes and, or or xor on two booleans or on two numbers' bits, into left. */
static int
apply_logic(
	enum calculator_code code,
	struct calculator_value *left,
	const struct calculator_value *right)
{
	long first;
	long second;
	uint32_t bits;
	int error;

	/* A boolean and a number do not go together. */
	if (left->boolean != right->boolean)
		return PDF_EFORMAT;

	/* Takes the first value's bits; a boolean is 0 or 1. */
	if (left->boolean) {
		first = (long)left->number;
		second = (long)right->number;
	} else {
		error = to_integer(left, &first);
		if (error != 0)
			return error;
		error = to_integer(right, &second);
		if (error != 0)
			return error;
	}

	/* Combines the bits. */
	switch (code) {
	case CODE_AND:
		bits = (uint32_t)first & (uint32_t)second;
		break;
	case CODE_OR:
		bits = (uint32_t)first | (uint32_t)second;
		break;
	case CODE_XOR:
		bits = (uint32_t)first ^ (uint32_t)second;
		break;
	default:
		return PDF_EFORMAT;
	}

	/* The result keeps the kind of the two values. */
	left->number = to_signed(bits);

	/* Succeeded: left holds the result. */
	return 0;
}

/* Compares two values and puts the boolean answer into left. */
static int
apply_relation(
	enum calculator_code code,
	struct calculator_value *left,
	const struct calculator_value *right)
{
	int equal;
	int answer;

	/* Values of different kinds are never equal. */
	equal = 0;
	if (left->boolean == right->boolean && left->number == right->number)
		equal = 1;

	/* Only numbers have an order. */
	if (code != CODE_EQ && code != CODE_NE) {
		if (left->boolean || right->boolean)
			return PDF_EFORMAT;
	}

	/* Answers the question the operator asks. */
	answer = 0;
	switch (code) {
	case CODE_EQ:
		answer = equal;
		break;
	case CODE_NE:
		if (!equal)
			answer = 1;
		break;
	case CODE_GT:
		if (left->number > right->number)
			answer = 1;
		break;
	case CODE_GE:
		if (left->number >= right->number)
			answer = 1;
		break;
	case CODE_LT:
		if (left->number < right->number)
			answer = 1;
		break;
	case CODE_LE:
		if (left->number <= right->number)
			answer = 1;
		break;
	default:
		return PDF_EFORMAT;
	}

	/* The answer is a boolean. */
	left->number = (double)answer;
	left->boolean = 1;

	/* Succeeded: left holds the answer. */
	return 0;
}

/* Runs copy, index or roll, which take their counts from the top of the stack. */
static int
apply_stack(
	enum calculator_code code,
	struct calculator_value *stack,
	int *depth)
{
	struct calculator_value moved[PDF_CALCULATOR_STACK_MAX];
	long count;
	long turns;
	int top;
	int base;
	int index;
	int error;

	/* roll takes how far to turn from the top, above the count. */
	top = *depth;
	turns = 0;
	if (code == CODE_ROLL) {
		error = to_integer(&stack[top - 1], &turns);
		if (error != 0)
			return error;
		top--;
	}

	/* Takes the count, which all three have. */
	error = to_integer(&stack[top - 1], &count);
	if (error != 0)
		return error;
	top--;

	/* A count below 0 means nothing. */
	if (count < 0)
		return PDF_EFORMAT;

	/* index pushes a copy of the value count places below the top. */
	if (code == CODE_INDEX) {
		if (count >= top)
			return PDF_EFORMAT;
		stack[top] = stack[top - 1 - count];
		*depth = top + 1;

		/* Succeeded: the value is on the top. */
		return 0;
	}

	/* copy and roll work on the count values at the top. */
	if (count > top)
		return PDF_EFORMAT;
	base = top - (int)count;

	/* copy pushes them again, when the stack has the room. */
	if (code == CODE_COPY) {
		if (top + count > PDF_CALCULATOR_STACK_MAX)
			return PDF_EFORMAT;
		memcpy(&stack[top], &stack[base], (size_t)count * sizeof(stack[0]));
		*depth = top + (int)count;

		/* Succeeded: the values are there twice. */
		return 0;
	}

	/* The counts are gone; turning no values changes nothing. */
	*depth = top;
	if (count == 0)
		return 0;

	/* Makes the turn the same one counted forwards, within the group. */
	turns %= count;
	if (turns < 0)
		turns += count;

	/* Moves each value up by the turn, the top ones coming round to the bottom. */
	for (index = 0; index < count; index++)
		moved[(index + turns) % count] = stack[base + index];
	memcpy(&stack[base], moved, (size_t)count * sizeof(stack[0]));

	/* Succeeded: the group is turned. */
	return 0;
}

/* Puts an arithmetic result into a value; one too large, infinite or NaN is refused. */
static int
store_result(
	struct calculator_value *value,
	double number)
{
	/* NaN fails both comparisons. */
	if (!(number > -CALCULATOR_RESULT_LIMIT && number < CALCULATOR_RESULT_LIMIT))
		return PDF_EFORMAT;

	/* The result is a number. */
	value->number = number;
	value->boolean = 0;

	/* Succeeded: the value holds the result. */
	return 0;
}

/* Takes a number as a 32-bit integer, cutting a fraction toward 0. */
static int
to_integer(
	const struct calculator_value *value,
	long *integer)
{
	/* A boolean is no integer. */
	if (value->boolean)
		return PDF_EFORMAT;

	/* Refuses a number a 32-bit integer cannot hold, and NaN. */
	if (!(value->number >= -2147483648.0 && value->number <= 2147483647.0))
		return PDF_EFORMAT;
	*integer = (long)value->number;

	/* Succeeded: integer is the number's whole part. */
	return 0;
}

/* Reads 32 bits as a signed integer without a signed overflow. */
static double
to_signed(
	uint32_t bits)
{
	/* The upper half stands for the negative numbers. */
	if (bits > 2147483647U)
		return (double)bits - 4294967296.0;

	/* The lower half is its own value. */
	return (double)bits;
}
