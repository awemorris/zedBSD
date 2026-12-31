/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The running part of the boot loader's Forth: the table of the built-in
 * words, the running of one instruction and the writing of numbers.
 *
 * The table says how many numbers each word takes and leaves, and that is
 * checked in one place before the word runs.  Arithmetic is done without a
 * sign, so that a number that overflows wraps around.
 */

#include "bootloader/common/ok-forth-internal.h"

/* The most bytes one number takes in a list: a sign, 19 or 20 digits and a space. */
#define OK_NUMBER_TEXT_MAX 21U

/* The most digits of a 64 bit number in the smallest base. */
#define OK_DIGITS_MAX 64U

/* The base of the sign bit, the smallest signed number. */
#define OK_SIGN_BIT (UINT64_C(1) << 63)

/*
 * The built-in words.  The rows of the words that run are in the order of
 * their cell kinds; the words that act while they are read follow.
 */
const struct ok_forth_builtin ok_forth_builtins[] = {
	{ "dup", OK_CELL_DUP, 1, 2, 0 },
	{ "?dup", OK_CELL_QUESTION_DUP, 1, 2, 0 },
	{ "drop", OK_CELL_DROP, 1, 0, 0 },
	{ "swap", OK_CELL_SWAP, 2, 2, 0 },
	{ "over", OK_CELL_OVER, 2, 3, 0 },
	{ "rot", OK_CELL_ROT, 3, 3, 0 },
	{ "nip", OK_CELL_NIP, 2, 1, 0 },
	{ "tuck", OK_CELL_TUCK, 2, 3, 0 },
	{ "2dup", OK_CELL_TWO_DUP, 2, 4, 0 },
	{ "2drop", OK_CELL_TWO_DROP, 2, 0, 0 },
	{ "depth", OK_CELL_DEPTH, 0, 1, 0 },
	{ "clear", OK_CELL_CLEAR, 0, 0, 0 },
	{ "+", OK_CELL_ADD, 2, 1, 0 },
	{ "-", OK_CELL_SUBTRACT, 2, 1, 0 },
	{ "*", OK_CELL_MULTIPLY, 2, 1, 0 },
	{ "/", OK_CELL_DIVIDE, 2, 1, 0 },
	{ "mod", OK_CELL_MOD, 2, 1, 0 },
	{ "/mod", OK_CELL_DIVIDE_MOD, 2, 2, 0 },
	{ "negate", OK_CELL_NEGATE, 1, 1, 0 },
	{ "abs", OK_CELL_ABS, 1, 1, 0 },
	{ "min", OK_CELL_MIN, 2, 1, 0 },
	{ "max", OK_CELL_MAX, 2, 1, 0 },
	{ "1+", OK_CELL_ONE_PLUS, 1, 1, 0 },
	{ "1-", OK_CELL_ONE_MINUS, 1, 1, 0 },
	{ "and", OK_CELL_AND, 2, 1, 0 },
	{ "or", OK_CELL_OR, 2, 1, 0 },
	{ "xor", OK_CELL_XOR, 2, 1, 0 },
	{ "invert", OK_CELL_INVERT, 1, 1, 0 },
	{ "lshift", OK_CELL_LEFT_SHIFT, 2, 1, 0 },
	{ "rshift", OK_CELL_RIGHT_SHIFT, 2, 1, 0 },
	{ "=", OK_CELL_EQUAL, 2, 1, 0 },
	{ "<>", OK_CELL_NOT_EQUAL, 2, 1, 0 },
	{ "<", OK_CELL_LESS, 2, 1, 0 },
	{ ">", OK_CELL_GREATER, 2, 1, 0 },
	{ "<=", OK_CELL_LESS_EQUAL, 2, 1, 0 },
	{ ">=", OK_CELL_GREATER_EQUAL, 2, 1, 0 },
	{ "u<", OK_CELL_UNSIGNED_LESS, 2, 1, 0 },
	{ "0=", OK_CELL_ZERO_EQUAL, 1, 1, 0 },
	{ "0<", OK_CELL_ZERO_LESS, 1, 1, 0 },
	{ "true", OK_CELL_TRUE, 0, 1, 0 },
	{ "false", OK_CELL_FALSE, 0, 1, 0 },
	{ ".", OK_CELL_DOT, 1, 0, 0 },
	{ "u.", OK_CELL_UNSIGNED_DOT, 1, 0, 0 },
	{ ".d", OK_CELL_DOT_DECIMAL, 1, 0, 0 },
	{ ".h", OK_CELL_DOT_HEX, 1, 0, 0 },
	{ ".s", OK_CELL_DOT_STACK, 0, 0, 0 },
	{ "cr", OK_CELL_CR, 0, 0, 0 },
	{ "space", OK_CELL_SPACE, 0, 0, 0 },
	{ "emit", OK_CELL_EMIT, 1, 0, 0 },
	{ "type", OK_CELL_TYPE, 2, 0, 0 },
	{ "hex", OK_CELL_HEX, 0, 0, 0 },
	{ "decimal", OK_CELL_DECIMAL, 0, 0, 0 },
	{ "evaluate", OK_CELL_EVALUATE, 2, 0, 0 },
	{ "eval", OK_CELL_EVAL, 2, 0, 0 },
	{ ">r", OK_CELL_TO_RETURN, 1, 0, OK_BUILTIN_DEFINITION },
	{ "r>", OK_CELL_FROM_RETURN, 0, 1, OK_BUILTIN_DEFINITION },
	{ "r@", OK_CELL_FETCH_RETURN, 0, 1, OK_BUILTIN_DEFINITION },
	{ "i", OK_CELL_I, 0, 1, OK_BUILTIN_DEFINITION },
	{ "j", OK_CELL_J, 0, 1, OK_BUILTIN_DEFINITION },
	{ "leave", OK_CELL_LEAVE, 0, 0, OK_BUILTIN_DEFINITION },
	{ "unloop", OK_CELL_UNLOOP, 0, 0, OK_BUILTIN_DEFINITION },
	{ "exit", OK_CELL_EXIT, 0, 0, OK_BUILTIN_DEFINITION },
	{ "abort", OK_CELL_ABORT, 0, 0, 0 },
	{ ":", OK_READ_COLON, 0, 0, OK_BUILTIN_READ },
	{ ";", OK_READ_SEMICOLON, 0, 0, OK_BUILTIN_READ },
	{ "constant", OK_READ_CONSTANT, 0, 0, OK_BUILTIN_READ },
	{ "value", OK_READ_VALUE, 0, 0, OK_BUILTIN_READ },
	{ "to", OK_READ_TO, 0, 0, OK_BUILTIN_READ },
	{ "recurse", OK_READ_RECURSE, 0, 0, OK_BUILTIN_READ },
	{ "if", OK_READ_IF, 0, 0, OK_BUILTIN_READ },
	{ "else", OK_READ_ELSE, 0, 0, OK_BUILTIN_READ },
	{ "then", OK_READ_THEN, 0, 0, OK_BUILTIN_READ },
	{ "do", OK_READ_DO, 0, 0, OK_BUILTIN_READ },
	{ "?do", OK_READ_QUESTION_DO, 0, 0, OK_BUILTIN_READ },
	{ "loop", OK_READ_LOOP, 0, 0, OK_BUILTIN_READ },
	{ "+loop", OK_READ_PLUS_LOOP, 0, 0, OK_BUILTIN_READ },
	{ "begin", OK_READ_BEGIN, 0, 0, OK_BUILTIN_READ },
	{ "until", OK_READ_UNTIL, 0, 0, OK_BUILTIN_READ },
	{ "again", OK_READ_AGAIN, 0, 0, OK_BUILTIN_READ },
	{ "while", OK_READ_WHILE, 0, 0, OK_BUILTIN_READ },
	{ "repeat", OK_READ_REPEAT, 0, 0, OK_BUILTIN_READ },
	{ "\"", OK_READ_STRING, 0, 0, OK_BUILTIN_READ },
	{ ".\"", OK_READ_PRINT, 0, 0, OK_BUILTIN_READ },
	{ "d#", OK_READ_DECIMAL_NUMBER, 0, 0, OK_BUILTIN_READ },
	{ "h#", OK_READ_HEX_NUMBER, 0, 0, OK_BUILTIN_READ },
	{ "\\", OK_READ_LINE_COMMENT, 0, 0, OK_BUILTIN_READ },
	{ "(", OK_READ_COMMENT, 0, 0, OK_BUILTIN_READ }
};

/* How many rows the table has. */
const unsigned ok_forth_builtin_count = sizeof(ok_forth_builtins) / sizeof(ok_forth_builtins[0]);

static void builtin_run(struct zbl_ok_forth *forth, unsigned cell);
static void stack_run(struct zbl_ok_forth *forth, unsigned cell);
static void arithmetic_run(struct zbl_ok_forth *forth, unsigned cell);
static void division_run(struct zbl_ok_forth *forth, unsigned cell);
static void single_run(struct zbl_ok_forth *forth, unsigned cell);
static void compare_run(struct zbl_ok_forth *forth, unsigned cell);
static void output_run(struct zbl_ok_forth *forth, unsigned cell);
static void return_run(struct zbl_ok_forth *forth, unsigned cell);
static void operand_run(struct zbl_ok_forth *forth, unsigned cell);
static void loop_run(struct zbl_ok_forth *forth, unsigned cell);
static int loop_find(const struct zbl_ok_forth *forth, unsigned skip);
static void exit_run(struct zbl_ok_forth *forth);
static void evaluate_run(struct zbl_ok_forth *forth);
static int text_range(struct zbl_ok_forth *forth, int64_t offset, int64_t length);
static void number_write(struct zbl_ok_forth *forth, int64_t number, unsigned base, int is_signed);
static int64_t truth(int condition);

/*
 * Runs the instruction of one kind.
 *
 * The place is at the first operand of the instruction, or not used by a
 * built-in word that has none.
 */
void
ok_forth_cell_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	/* The kinds from OK_CELL_NUMBER on have operands and no name. */
	if (cell < OK_CELL_NUMBER) {
		builtin_run(forth, cell);
		return;
	}

	/* The others run with their operands. */
	operand_run(forth, cell);
}

/*
 * Writes as much of a pending output as fits.
 */
void
ok_forth_pending_write(
	struct zbl_ok_forth *forth)
{
	const char *bytes;

	/* A list of the stack is written a whole number at a time. */
	if (forth->pending == OK_PENDING_STACK) {
		/* Writes numbers while the next one fits. */
		while (forth->pending_offset < forth->depth && forth->out_length + OK_NUMBER_TEXT_MAX <= ZBL_OK_OUT_MAX) {
			number_write(forth, forth->stack[forth->pending_offset], forth->base, 1);
			forth->pending_offset++;
		}

		/* The list is done when the top was written. */
		if (forth->pending_offset >= forth->depth)
			forth->pending = OK_PENDING_NONE;
		return;
	}

	/* A text comes from the text storage, or from the source that is being read. */
	bytes = forth->text;
	if (forth->pending == OK_PENDING_SOURCE)
		bytes = forth->sources[forth->source_depth - 1].bytes;

	/* Writes bytes while they fit. */
	while (forth->pending_length != 0 && forth->out_length < ZBL_OK_OUT_MAX) {
		ok_forth_put(forth, bytes[forth->pending_offset]);
		forth->pending_offset++;
		forth->pending_length--;
	}

	/* The text is done when nothing is left. */
	if (forth->pending_length == 0)
		forth->pending = OK_PENDING_NONE;
}

/* Runs a built-in word, after seeing that the data stack has what it takes and room for what it leaves. */
static void
builtin_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	const struct ok_forth_builtin *builtin;

	/* Takes the row of the word. */
	builtin = &ok_forth_builtins[cell];

	/* Refuses a word the stack has not enough numbers for. */
	if (forth->depth < builtin->uses) {
		ok_forth_error(forth, "Stack Underflow");
		return;
	}

	/* Refuses a word the stack has no room for. */
	if (forth->depth - builtin->uses + builtin->leaves > ZBL_OK_STACK_MAX) {
		ok_forth_error(forth, "Stack Overflow");
		return;
	}

	/* The kinds are grouped by what the words do. */
	if (cell <= OK_CELL_CLEAR) {
		stack_run(forth, cell);
	} else if (cell == OK_CELL_DIVIDE || cell == OK_CELL_MOD || cell == OK_CELL_DIVIDE_MOD) {
		division_run(forth, cell);
	} else if (cell == OK_CELL_NEGATE ||
		   cell == OK_CELL_ABS ||
		   cell == OK_CELL_ONE_PLUS ||
		   cell == OK_CELL_ONE_MINUS ||
		   cell == OK_CELL_INVERT) {
		single_run(forth, cell);
	} else if (cell <= OK_CELL_RIGHT_SHIFT) {
		arithmetic_run(forth, cell);
	} else if (cell <= OK_CELL_FALSE) {
		compare_run(forth, cell);
	} else if (cell <= OK_CELL_DECIMAL) {
		output_run(forth, cell);
	} else if (cell == OK_CELL_EVALUATE || cell == OK_CELL_EVAL) {
		evaluate_run(forth);
	} else if (cell == OK_CELL_ABORT) {
		ok_forth_abort(forth);
	} else {
		return_run(forth, cell);
	}
}

/* Moves numbers about on the data stack. */
static void
stack_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	int64_t *stack;
	int64_t first;
	int64_t second;
	int64_t third;
	unsigned depth;

	/* Takes the stack. */
	stack = forth->stack;
	depth = forth->depth;

	/* Each word rearranges the top of the stack. */
	switch (cell) {
	case OK_CELL_DUP:
		stack[depth] = stack[depth - 1];
		depth++;
		break;
	case OK_CELL_QUESTION_DUP:
		/* Only a number other than 0 is copied. */
		if (stack[depth - 1] != 0) {
			stack[depth] = stack[depth - 1];
			depth++;
		}

		break;
	case OK_CELL_DROP:
		depth--;
		break;
	case OK_CELL_SWAP:
		first = stack[depth - 2];
		stack[depth - 2] = stack[depth - 1];
		stack[depth - 1] = first;
		break;
	case OK_CELL_OVER:
		stack[depth] = stack[depth - 2];
		depth++;
		break;
	case OK_CELL_ROT:
		first = stack[depth - 3];
		second = stack[depth - 2];
		third = stack[depth - 1];
		stack[depth - 3] = second;
		stack[depth - 2] = third;
		stack[depth - 1] = first;
		break;
	case OK_CELL_NIP:
		stack[depth - 2] = stack[depth - 1];
		depth--;
		break;
	case OK_CELL_TUCK:
		first = stack[depth - 2];
		second = stack[depth - 1];
		stack[depth - 2] = second;
		stack[depth - 1] = first;
		stack[depth] = second;
		depth++;
		break;
	case OK_CELL_TWO_DUP:
		stack[depth] = stack[depth - 2];
		stack[depth + 1] = stack[depth - 1];
		depth += 2;
		break;
	case OK_CELL_TWO_DROP:
		depth -= 2;
		break;
	case OK_CELL_DEPTH:
		stack[depth] = (int64_t)depth;
		depth++;
		break;
	default:
		depth = 0;
		break;
	}

	/* Publishes the new depth. */
	forth->depth = depth;
}

/* Replaces the two numbers on top with one made from them. */
static void
arithmetic_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	uint64_t first;
	uint64_t second;
	uint64_t result;

	/* Takes the two numbers. */
	first = (uint64_t)forth->stack[forth->depth - 2];
	second = (uint64_t)forth->stack[forth->depth - 1];

	/* The numbers are taken without a sign, so that overflow wraps around. */
	switch (cell) {
	case OK_CELL_ADD:
		result = first + second;
		break;
	case OK_CELL_SUBTRACT:
		result = first - second;
		break;
	case OK_CELL_MULTIPLY:
		result = first * second;
		break;
	case OK_CELL_MIN:
		/* The smaller of the two, compared with their signs. */
		result = first;
		if ((int64_t)second < (int64_t)first)
			result = second;
		break;
	case OK_CELL_MAX:
		/* The larger of the two, compared with their signs. */
		result = first;
		if ((int64_t)second > (int64_t)first)
			result = second;
		break;
	case OK_CELL_AND:
		result = first & second;
		break;
	case OK_CELL_OR:
		result = first | second;
		break;
	case OK_CELL_XOR:
		result = first ^ second;
		break;
	case OK_CELL_LEFT_SHIFT:
		/* A count outside 0 to 63, which includes a negative one, leaves 0. */
		result = 0;
		if (second < 64)
			result = first << second;
		break;
	default:
		/* The right shift brings in zeros. */
		result = 0;
		if (second < 64)
			result = first >> second;
		break;
	}

	/* Puts the result where the two were. */
	forth->depth--;
	forth->stack[forth->depth - 1] = (int64_t)result;
}

/* Divides, rounding the quotient down so that the remainder has the sign of the divisor. */
static void
division_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	int64_t dividend;
	int64_t divisor;
	int64_t quotient;
	int64_t remainder;

	/* Takes the two numbers. */
	dividend = forth->stack[forth->depth - 2];
	divisor = forth->stack[forth->depth - 1];

	/* Refuses to divide by zero. */
	if (divisor == 0) {
		ok_forth_error(forth, "Divide by zero");
		return;
	}

	/* The smallest number divided by -1 does not fit and stays itself. */
	if (divisor == -1 && (uint64_t)dividend == OK_SIGN_BIT) {
		quotient = dividend;
		remainder = 0;
	} else {
		quotient = dividend / divisor;
		remainder = dividend % divisor;

		/* C rounds toward zero; a remainder of the other sign moves one down. */
		if (remainder != 0 && (remainder < 0) != (divisor < 0)) {
			quotient--;
			remainder += divisor;
		}
	}

	/* Leaves the quotient, the remainder or both with the quotient on top. */
	if (cell == OK_CELL_DIVIDE_MOD) {
		forth->stack[forth->depth - 2] = remainder;
		forth->stack[forth->depth - 1] = quotient;
		return;
	}

	forth->depth--;
	forth->stack[forth->depth - 1] = quotient;

	/* 'mod' keeps the remainder instead. */
	if (cell == OK_CELL_MOD)
		forth->stack[forth->depth - 1] = remainder;
}

/* Changes the number on top. */
static void
single_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	uint64_t number;

	/* Takes the number. */
	number = (uint64_t)forth->stack[forth->depth - 1];

	/* The number is taken without a sign, so that the smallest one stays itself. */
	switch (cell) {
	case OK_CELL_NEGATE:
		number = 0 - number;
		break;
	case OK_CELL_ABS:
		/* A negative one is turned around. */
		if ((int64_t)number < 0)
			number = 0 - number;
		break;
	case OK_CELL_ONE_PLUS:
		number++;
		break;
	case OK_CELL_ONE_MINUS:
		number--;
		break;
	default:
		number = ~number;
		break;
	}

	/* Puts it back. */
	forth->stack[forth->depth - 1] = (int64_t)number;
}

/* Compares numbers and puts a truth on the stack. */
static void
compare_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	int64_t first;
	int64_t second;
	int64_t result;

	/* The two constants take nothing. */
	if (cell == OK_CELL_TRUE || cell == OK_CELL_FALSE) {
		forth->stack[forth->depth] = 0;

		/* 'true' has every bit set. */
		if (cell == OK_CELL_TRUE)
			forth->stack[forth->depth] = -1;
		forth->depth++;
		return;
	}

	/* The words with one number compare it with zero. */
	if (cell == OK_CELL_ZERO_EQUAL || cell == OK_CELL_ZERO_LESS) {
		first = forth->stack[forth->depth - 1];

		/* '0=' or '0<'. */
		if (cell == OK_CELL_ZERO_EQUAL)
			forth->stack[forth->depth - 1] = truth(first == 0);
		else
			forth->stack[forth->depth - 1] = truth(first < 0);
		return;
	}

	/* The others compare two numbers. */
	first = forth->stack[forth->depth - 2];
	second = forth->stack[forth->depth - 1];
	switch (cell) {
	case OK_CELL_EQUAL:
		result = truth(first == second);
		break;
	case OK_CELL_NOT_EQUAL:
		result = truth(first != second);
		break;
	case OK_CELL_LESS:
		result = truth(first < second);
		break;
	case OK_CELL_GREATER:
		result = truth(first > second);
		break;
	case OK_CELL_LESS_EQUAL:
		result = truth(first <= second);
		break;
	case OK_CELL_GREATER_EQUAL:
		result = truth(first >= second);
		break;
	default:
		result = truth((uint64_t)first < (uint64_t)second);
		break;
	}

	/* Puts the truth where the two were. */
	forth->depth--;
	forth->stack[forth->depth - 1] = result;
}

/* Writes, and changes the base numbers are read and written in. */
static void
output_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	int64_t number;
	int64_t offset;
	int64_t length;
	int fits;

	/* A word that writes a number or a byte takes it from the stack first. */
	switch (cell) {
	case OK_CELL_DOT:
		forth->depth--;
		number = forth->stack[forth->depth];
		number_write(forth, number, forth->base, 1);
		break;
	case OK_CELL_UNSIGNED_DOT:
		forth->depth--;
		number = forth->stack[forth->depth];
		number_write(forth, number, forth->base, 0);
		break;
	case OK_CELL_DOT_DECIMAL:
		forth->depth--;
		number = forth->stack[forth->depth];
		number_write(forth, number, 10, 1);
		break;
	case OK_CELL_DOT_HEX:
		forth->depth--;
		number = forth->stack[forth->depth];
		number_write(forth, number, 16, 1);
		break;
	case OK_CELL_DOT_STACK:
		/* An empty stack is said in a word; a list is written over several steps. */
		if (forth->depth == 0) {
			ok_forth_put(forth, 'E');
			ok_forth_put(forth, 'm');
			ok_forth_put(forth, 'p');
			ok_forth_put(forth, 't');
			ok_forth_put(forth, 'y');
			ok_forth_put(forth, ' ');
		} else {
			forth->pending = OK_PENDING_STACK;
			forth->pending_offset = 0;
		}

		break;
	case OK_CELL_CR:
		ok_forth_put(forth, '\n');
		break;
	case OK_CELL_SPACE:
		ok_forth_put(forth, ' ');
		break;
	case OK_CELL_EMIT:
		forth->depth--;
		ok_forth_put(forth, (char)(forth->stack[forth->depth] & 0x7f));
		break;
	case OK_CELL_TYPE:
		offset = forth->stack[forth->depth - 2];
		length = forth->stack[forth->depth - 1];
		forth->depth -= 2;
		fits = text_range(forth, offset, length);

		/* A range outside the storage was already reported. */
		if (!fits)
			break;
		forth->pending = OK_PENDING_TEXT;
		forth->pending_offset = (uint32_t)offset;
		forth->pending_length = (uint32_t)length;
		break;
	case OK_CELL_HEX:
		forth->base = 16;
		break;
	default:
		forth->base = 10;
		break;
	}
}

/* Uses the return stack: numbers put aside, the counters of loops and ending a definition. */
static void
return_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	const struct zbl_ok_return *top;
	int64_t number;
	int index;
	int kept;
	unsigned skip;

	/* The end of a definition looks for its own entry. */
	if (cell == OK_CELL_EXIT) {
		exit_run(forth);
		return;
	}

	/* A number put aside is taken back only from the top. */
	if (cell == OK_CELL_TO_RETURN) {
		forth->depth--;
		number = forth->stack[forth->depth];
		ok_forth_return_push(forth, ZBL_OK_RETURN_KEPT, 0, number, 0);
		return;
	}

	if (cell == OK_CELL_FROM_RETURN || cell == OK_CELL_FETCH_RETURN) {
		kept = 0;
		/* Looks whether the top is a number put aside. */
		if (forth->return_depth != 0) {
			top = &forth->returns[forth->return_depth - 1];

			/* A call or a loop on top is not one. */
			if (top->kind == ZBL_OK_RETURN_KEPT)
				kept = 1;
		}

		/* Refuses to take what is not there. */
		if (!kept) {
			ok_forth_error(forth, "Return Stack Underflow");
			return;
		}

		forth->stack[forth->depth] = forth->returns[forth->return_depth - 1].value;
		forth->depth++;

		/* 'r>' takes it away; 'r@' leaves it. */
		if (cell == OK_CELL_FROM_RETURN)
			forth->return_depth--;
		return;
	}

	/* The other words work on a loop, 'j' on the one outside. */
	skip = 0;
	if (cell == OK_CELL_J)
		skip = 1;
	index = loop_find(forth, skip);
	if (index < 0) {
		ok_forth_error(forth, "Return Stack Underflow");
		return;
	}

	/* The counter is read, or the loop and all above it are dropped. */
	switch (cell) {
	case OK_CELL_I:
	case OK_CELL_J:
		forth->stack[forth->depth] = forth->returns[index].value;
		forth->depth++;
		break;
	case OK_CELL_LEAVE:
		forth->place = forth->returns[index].code;
		forth->return_depth = (unsigned)index;
		break;
	default:
		forth->return_depth = (unsigned)index;
		break;
	}
}

/* Runs an instruction with operands, moving the place past them first. */
static void
operand_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	const int64_t *operand;
	uint32_t target;
	int64_t number;
	int64_t start;
	int64_t limit;
	int pushed;
	int taken;

	/* The operands are the cells at the place. */
	operand = &forth->code[forth->place];

	/* Each kind knows how many cells its operands take. */
	switch (cell) {
	case OK_CELL_NUMBER:
		forth->place += 1;
		ok_forth_push(forth, operand[0]);
		break;
	case OK_CELL_CALL:
		forth->place += 1;
		pushed = ok_forth_return_push(forth, ZBL_OK_RETURN_CALL, forth->place, 0, 0);
		/* Goes there unless the return stack was full. */
		if (pushed)
			forth->place = (uint32_t)operand[0];
		break;
	case OK_CELL_VALUE:
		forth->place += 1;
		ok_forth_push(forth, forth->words[operand[0]].value);
		break;
	case OK_CELL_TO:
		forth->place += 1;
		taken = ok_forth_pop(forth, &number);

		/* An empty stack was already reported. */
		if (taken)
			forth->words[operand[0]].value = number;
		break;
	case OK_CELL_GO:
		forth->place = (uint32_t)operand[0];
		break;
	case OK_CELL_GO_IF_ZERO:
		forth->place += 1;
		taken = ok_forth_pop(forth, &number);

		/* Jumps over the part that is not wanted. */
		if (taken && number == 0)
			forth->place = (uint32_t)operand[0];
		break;
	case OK_CELL_DO:
	case OK_CELL_DO_MAYBE:
		forth->place += 1;
		target = (uint32_t)operand[0];
		/* Refuses a loop without its two numbers. */
		if (forth->depth < 2) {
			ok_forth_error(forth, "Stack Underflow");
			break;
		}

		start = forth->stack[forth->depth - 1];
		limit = forth->stack[forth->depth - 2];
		forth->depth -= 2;

		/* '?do' with nothing to count skips the loop. */
		if (cell == OK_CELL_DO_MAYBE && start == limit)
			forth->place = target;
		else
			ok_forth_return_push(forth, ZBL_OK_RETURN_LOOP, target, start, limit);
		break;
	case OK_CELL_LOOP:
	case OK_CELL_LOOP_BY:
		loop_run(forth, cell);
		break;
	case OK_CELL_STRING:
		forth->place += 2;
		pushed = ok_forth_push(forth, operand[0]);
		/* The length goes on top unless the stack was full. */
		if (pushed)
			ok_forth_push(forth, operand[1]);
		break;
	case OK_CELL_PRINT:
		forth->place += 2;
		forth->pending = OK_PENDING_TEXT;
		forth->pending_offset = (uint32_t)operand[0];
		forth->pending_length = (uint32_t)operand[1];
		break;
	default:
		/* A command of the loader, with its text. */
		forth->place += 3;
		forth->command_set = 1;
		forth->command = (unsigned)operand[0];
		forth->argument.bytes = forth->text + operand[1];
		forth->argument.length = (size_t)operand[2];
		break;
	}
}

/* Counts a loop on and goes back to its start, unless the counter crossed its limit. */
static void
loop_run(
	struct zbl_ok_forth *forth,
	unsigned cell)
{
	struct zbl_ok_return *entry;
	uint32_t target;
	uint64_t increment;
	uint64_t distance;
	uint64_t moved;
	int64_t number;
	int index;
	int taken;
	int crossed;

	/* Takes the start of the loop. */
	target = (uint32_t)forth->code[forth->place];
	forth->place++;

	/* 'loop' counts by one, '+loop' by the number on the stack. */
	increment = 1;

	/* '+loop' takes its number. */
	if (cell == OK_CELL_LOOP_BY) {
		taken = ok_forth_pop(forth, &number);
		if (!taken)
			return;
		increment = (uint64_t)number;
	}

	/* Finds the loop that is counted. */
	index = loop_find(forth, 0);
	if (index < 0) {
		ok_forth_error(forth, "Return Stack Underflow");
		return;
	}

	entry = &forth->returns[index];

	/*
	 * The loop ends when the counter crosses the boundary between the limit
	 * and the number before it, going up or down.  Both sides are taken
	 * without a sign, so that the counter may wrap around.
	 */
	distance = (uint64_t)entry->value - (uint64_t)entry->limit;
	moved = distance + increment;
	crossed = 0;

	/* The sign of the distance to the limit changes when it is crossed. */
	if (((distance ^ moved) & (distance ^ increment) & OK_SIGN_BIT) != 0)
		crossed = 1;

	/* Leaves a finished loop. */
	if (crossed) {
		forth->return_depth = (unsigned)index;
		return;
	}

	/* Counts on and goes back. */
	entry->value = (int64_t)((uint64_t)entry->limit + moved);
	forth->place = target;
}

/* Returns the entry of the innermost loop, or of the one outside it for skip 1, or -1. */
static int
loop_find(
	const struct zbl_ok_forth *forth,
	unsigned skip)
{
	unsigned index;

	/* Looks from the top down to the call of the running definition, whose loops are its own. */
	for (index = forth->return_depth; index > 0; index--) {
		/* A call ends what belongs to the definition. */
		if (forth->returns[index - 1].kind == ZBL_OK_RETURN_CALL)
			return -1;

		/* Numbers put aside are not loops. */
		if (forth->returns[index - 1].kind != ZBL_OK_RETURN_LOOP)
			continue;

		/* Takes the first loop, or passes it to reach the outer one. */
		if (skip == 0)
			return (int)(index - 1);
		skip--;
	}

	/* There is no such loop. */
	return -1;
}

/* Ends a definition: drops its loops and numbers put aside and goes back to its caller. */
static void
exit_run(
	struct zbl_ok_forth *forth)
{
	/* Drops entries up to the nearest call, which says where to go. */
	while (forth->return_depth != 0) {
		forth->return_depth--;

		/* The call was found. */
		if (forth->returns[forth->return_depth].kind == ZBL_OK_RETURN_CALL) {
			forth->place = forth->returns[forth->return_depth].code;
			return;
		}
	}

	/* With no call, reading goes on. */
	forth->place = ZBL_OK_NOWHERE;
}

/* Reads a piece of the text storage as a line, and then goes on where the word was. */
static void
evaluate_run(
	struct zbl_ok_forth *forth)
{
	struct zbl_ok_source *source;
	int64_t offset;
	int64_t length;
	int fits;

	/* Takes the range of the text. */
	offset = forth->stack[forth->depth - 2];
	length = forth->stack[forth->depth - 1];
	forth->depth -= 2;

	/* Refuses a range outside the storage. */
	fits = text_range(forth, offset, length);
	if (!fits)
		return;

	/* Refuses one more level of evaluate. */
	if (forth->source_depth >= ZBL_OK_SOURCE_MAX) {
		ok_forth_error(forth, "Too deep");
		return;
	}

	/* The new source remembers where the code goes on. */
	source = &forth->sources[forth->source_depth];
	source->bytes = forth->text + offset;
	source->length = (size_t)length;
	source->position = 0;
	source->back = forth->place;
	forth->source_depth++;
	forth->place = ZBL_OK_NOWHERE;
}

/* Tells whether a place and a length are inside the text storage; if not, that is an error. */
static int
text_range(
	struct zbl_ok_forth *forth,
	int64_t offset,
	int64_t length)
{
	/* A negative number is large without its sign, so one check refuses it too. */
	if ((uint64_t)offset > ZBL_OK_TEXT_MAX || (uint64_t)length > ZBL_OK_TEXT_MAX - (uint64_t)offset) {
		ok_forth_error(forth, "Bad string");
		return 0;
	}

	/* Succeeded: the range is inside. */
	return 1;
}

/* Writes a number in a base, with its sign if it is signed, and a space. */
static void
number_write(
	struct zbl_ok_forth *forth,
	int64_t number,
	unsigned base,
	int is_signed)
{
	static const char digits[] = "0123456789abcdef";
	char written[OK_DIGITS_MAX];
	uint64_t magnitude;
	unsigned count;

	/* A negative number is written as '-' and its size. */
	magnitude = (uint64_t)number;
	if (is_signed && number < 0) {
		ok_forth_put(forth, '-');
		magnitude = 0 - magnitude;
	}

	/* Makes the digits from the lowest. */
	count = 0;
	do {
		written[count] = digits[magnitude % base];
		count++;
		magnitude /= base;
	} while (magnitude != 0);

	/* Writes them from the highest. */
	while (count != 0) {
		count--;
		ok_forth_put(forth, written[count]);
	}

	ok_forth_put(forth, ' ');
}

/* Turns a condition into the truth of Forth: all bits set, or none. */
static int64_t
truth(
	int condition)
{
	/* A true condition is -1. */
	if (condition)
		return -1;

	/* A false one is 0. */
	return 0;
}
