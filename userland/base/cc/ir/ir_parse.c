/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text form of IR: reading.
 *
 * The reader takes untrusted text line by line, never reads past its end,
 * and always ends.  Registers and blocks are mapped from their numbers in
 * the text to the function's own as they are met; a function is checked to
 * define every block it names before it is accepted.
 *
 * The text is read twice.  The first pass only creates the symbols named by
 * the object, declare and func lines, so that the symbol numbers follow the
 * order of those lines (which is the order the printer wrote them in) and a
 * body may name a symbol that is defined further down.  The second pass
 * reads everything and builds the module.  Text register vN becomes register
 * N of the function and text block bN becomes block N, so reading a printed
 * module and printing it again gives the same text.
 *
 * Everything the reader passes on to the construction functions is checked
 * first: those functions stop the program on a broken invariant, which input
 * text must never be able to cause.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "ir/ir.h"

/*
 * How much the reader knows of a register's type: nothing, a type given by
 * a use, or a type given by a definition.
 */
enum parse_vreg_state {
	PARSE_VREG_UNTYPED,
	PARSE_VREG_USED,
	PARSE_VREG_DEFINED
};

/*
 * What a slot of the function being read is: made by its own line, made by
 * an aggregate parameter, or only made room for until its line comes.
 */
enum parse_slot_state {
	PARSE_SLOT_MADE,
	PARSE_SLOT_PARAM,
	PARSE_SLOT_PENDING
};

/*
 * The largest jump the reader takes over registers or blocks it has not
 * seen yet, so that one huge number in the text cannot ask for a huge
 * table.
 */
#define PARSE_MAX_GAP 4096UL

/*
 * One parameter read from a function head, kept until the head is complete.
 */
struct parse_head_param {
	enum ir_type type;
	const struct ir_agg *agg;
	unsigned long number;		/* the register number, or the slot number of an aggregate */
};

/*
 * The reader's position and the function being built.  It holds the text,
 * the position, line and column, the module, the current function and its
 * builder, the table of aggregate layouts, and the maps from text block and
 * register numbers to the function's own.  It lives for one ir_parse call.
 */
struct parse_state {
	const char *text;
	size_t length;
	size_t position;		/* the next byte of the current line to read */
	size_t line_start;
	size_t line_end;		/* the end of the current line: its newline or the end of the text */
	unsigned long line;
	const char *name;		/* the name of the text in messages */
	struct ir_module *module;
	int pass;			/* 0: create the symbols; 1: read everything */
	int failed;			/* a diagnostic was written; reading stops */
	int items;			/* how many items (layouts and symbols) were read */
	struct ir_func *func;		/* the function being read, or NULL */
	struct ir_builder builder;
	int in_func;
	struct ir_symbol *object;	/* the object whose body is being read, or NULL */
	struct ir_data *data;
	uint64_t filled;		/* bytes of the object body read so far */
	struct zc_vec aggs;		/* const struct ir_agg *, by text number */
	struct zc_vec vreg_state;	/* unsigned char (enum parse_vreg_state), by register */
	unsigned label_count;		/* blocks whose label was read; the next label's number */
	unsigned param_slots;		/* slots made by the head: the aggregate parameters' and the room below them */
	struct zc_vec slot_state;	/* unsigned char (enum parse_slot_state), by slot */
	struct zc_buf scratch;		/* a NUL-terminated copy of a name, for lookups */
	struct zc_buf string;		/* the decoded bytes of a string */
	const char *last_file;		/* the file name of the last position read, to share it */
	enum ir_rmw_op rmw_op;		/* the operation named by an atomic.rmw opcode */
	int signal_fence;		/* the opcode was fence.signal */
	int trap_marker;		/* the opcode was unreachable.trap */
	int saves_all;			/* the attribute words just read held saves_all */
	int inline_mode_word;		/* the attribute words just read named an inline mode: an enum ir_inline_mode, IR_INLINE_DEFAULT when none */
	int returns_twice;		/* the attribute words just read held returnstwice */
	int msabi;			/* the attribute words just read held msabi */
	unsigned regparm;		/* the attribute words just read held regparm1 to regparm3: that number, else 0 */
};

static int parse_line(struct parse_state *state);
static int parse_agg(struct parse_state *state);
static int parse_asm(struct parse_state *state);
static int parse_object(struct parse_state *state);
static int parse_object_body_line(struct parse_state *state, struct ir_symbol *symbol, uint64_t *filled);
static int parse_declare(struct parse_state *state);
static int parse_func_head(struct parse_state *state);
static int parse_scope(struct parse_state *state);
static int parse_slot(struct parse_state *state);
static int parse_scope_mark(struct parse_state *state, uint32_t *scope);
static int parse_omp_region(struct parse_state *state);
static int parse_omp_range(struct parse_state *state, const char *word, char letter, uint32_t *begin, uint32_t *end);
static int parse_omp_operand(struct parse_state *state, struct ir_operand *operand);
static int parse_label(struct parse_state *state);
static int parse_inst(struct parse_state *state);
static int parse_opcode(struct parse_state *state, enum ir_op *op, enum ir_cond *cond, enum ir_type *type, enum ir_type *from);
static int parse_operand(struct parse_state *state, enum ir_type type, struct ir_operand *operand);
static int parse_address(struct parse_state *state, struct ir_operand *base, int64_t *offset);
static int parse_call(struct parse_state *state, struct ir_inst *draft);
static int parse_switch(struct parse_state *state, struct ir_inst *draft);
static int parse_asm_inst(struct parse_state *state, struct ir_inst *draft);
static int parse_atomic(struct parse_state *state, struct ir_inst *draft);
static int parse_order(struct parse_state *state, enum ir_memory_order *order);
static int parse_int(struct parse_state *state, int64_t *value);
static int parse_uint(struct parse_state *state, uint64_t *value);
static int parse_name(struct parse_state *state, char prefix, const char **name, size_t *length);
static int parse_string(struct parse_state *state, struct zc_buf *text);
static int expect_word(struct parse_state *state, const char *word);
static int at_word(struct parse_state *state, const char *word);
static void skip_blanks(struct parse_state *state);
static ir_vreg vreg_map(struct parse_state *state, unsigned long number, enum ir_type type, int is_definition);
static struct ir_block *block_map(struct parse_state *state, unsigned long number);
static int finish_func(struct parse_state *state);
static void parse_error(struct parse_state *state, const char *what);
static void error_format(struct parse_state *state, const char *format, ...);
static int peek(struct parse_state *state);
static int peek_at(struct parse_state *state, size_t distance);
static int at_end(struct parse_state *state);
static int expect_end(struct parse_state *state);
static int accept_char(struct parse_state *state, char wanted);
static int expect_char(struct parse_state *state, char wanted);
static int is_digit(int character);
static int is_hex_digit(int character);
static int is_word_char(int character);
static int is_name_start(int character);
static int is_name_char(int character);
static int parse_operand_ex(struct parse_state *state, enum ir_type type, int allow_offset, struct ir_operand *operand);
static int parse_bracketed(struct parse_state *state, struct ir_operand *operand);
static int parse_term(struct parse_state *state, int64_t *value);
static int parse_decimal_number(struct parse_state *state, unsigned long *value);
static int parse_type_word(struct parse_state *state, int allow_void, int allow_blk, enum ir_type *type);
static int parse_agg_ref(struct parse_state *state, const struct ir_agg **agg);
static int parse_attrs(struct parse_state *state, struct ir_symbol *symbol);
static int reject_inline_words(struct parse_state *state);
static int parse_linkage(struct parse_state *state, struct ir_symbol *symbol);
static int parse_trailers(struct parse_state *state, struct ir_inst *draft);
static int parse_const_value(struct parse_state *state, struct ir_inst *draft);
static int parse_align(struct parse_state *state, unsigned *align);
static int parse_symbol_ref(struct parse_state *state, int must_exist, enum ir_symbol_kind kind, uint32_t *index);
static int lookup_symbol(struct parse_state *state, const char *name, size_t length, uint32_t *index);
static int match_type(const char *text, size_t length, int allow_void, int allow_blk, enum ir_type *type);
static int next_segment(const char **rest, size_t *rest_length, const char **segment, size_t *segment_length);
static enum ir_type result_type_of(enum ir_op op, enum ir_type type, enum ir_type pointer);
static enum ir_type fixed_type_of(enum ir_op op, enum ir_type type, enum ir_type pointer);
static int fits_unsigned(uint64_t value, unsigned bits);

/*
 * Reads the text form into module, which the caller initialized.
 *
 * The text is untrusted: the reader never reads outside it and always
 * ends.  name is used in messages.  Returns 0, or -1 after diagnostics.
 */
int
ir_parse(
	const char *text,
	size_t length,
	const char *name,
	struct ir_module *module)
{
	struct parse_state state;
	size_t index;
	unsigned long line_number;
	int status;

	/* Starts the reader at the beginning of the text. */
	memset(&state, 0, sizeof(state));
	state.text = text;
	state.length = length;
	state.name = name;
	if (name == NULL)
		state.name = "<input>";

	state.module = module;
	zc_vec_init(&state.aggs, sizeof(const struct ir_agg *));
	zc_vec_init(&state.vreg_state, 1);
	zc_vec_init(&state.slot_state, 1);
	zc_buf_init(&state.scratch);
	zc_buf_init(&state.string);

	/* A NUL byte has no place in the text form, and the reader relies on there being none. */
	line_number = 1;
	for (index = 0;
	     index < length;
	     index++) {
		if (text[index] == '\n')
			line_number++;

		if (text[index] == '\0') {
			state.line = line_number;
			state.line_start = 0;
			state.position = 0;
			state.line_end = length;
			parse_error(&state, "NUL byte in the text");
			break;
		}
	}

	/* The first pass creates the symbols, the second reads everything. */
	for (state.pass = 0;
	     state.pass < 2 && !state.failed;
	     state.pass++) {
		state.line = 0;
		state.line_start = 0;
		state.func = NULL;
		state.in_func = 0;
		state.object = NULL;
		while (!state.failed && state.line_start < length) {
			/* Finds the end of this line. */
			state.line_end = state.line_start;
			while (state.line_end < length && text[state.line_end] != '\n')
				state.line_end++;

			state.line++;
			state.position = state.line_start;

			/* Reads the line, then moves past its newline. */
			status = parse_line(&state);
			if (status != 0 && !state.failed)
				parse_error(&state, "malformed line");

			state.line_start = state.line_end + 1;
		}

		/* The text must not end in the middle of an object or a function. */
		if (!state.failed && state.pass == 1) {
			if (state.object != NULL)
				parse_error(&state, "the text ends inside an object body");
			else if (state.in_func)
				parse_error(&state, "the text ends inside a function body");
		}
	}

	/* A text with no items at all is an error rather than an empty module. */
	if (!state.failed && state.items == 0)
		parse_error(&state, "the text has no declarations");

	/* Releases the reader's own tables; the module keeps what was built. */
	zc_vec_free(&state.aggs);
	zc_vec_free(&state.vreg_state);
	zc_vec_free(&state.slot_state);
	zc_buf_free(&state.scratch);
	zc_buf_free(&state.string);

	/* Reports that the text was not accepted. */
	if (state.failed)
		return -1;

	/* Succeeded: the module holds what the text described. */
	return 0;
}

/* Reads one line of the text form. */
static int
parse_line(
	struct parse_state *state)
{
	int status;
	int character;

	/* A blank line or one holding only a comment has nothing to read. */
	skip_blanks(state);
	if (at_end(state))
		return 0;

	/* The first pass looks only at the lines that make symbols; body lines never start with these words. */
	if (state->pass == 0) {
		if (at_word(state, "object"))
			return parse_object(state);

		if (at_word(state, "declare"))
			return parse_declare(state);

		if (at_word(state, "func"))
			return parse_func_head(state);

		return 0;
	}

	/* Inside an object body only bytes, ptr and the closing brace are allowed. */
	if (state->object != NULL) {
		status = parse_object_body_line(state, state->object, &state->filled);
		if (status != 0)
			return status;

		return expect_end(state);
	}

	/* Inside a function: scopes, slots, labels, the closing brace, or an instruction. */
	if (state->in_func) {
		character = peek(state);
		if (character == '}') {
			state->position++;
			status = finish_func(state);
			if (status != 0)
				return status;

			return expect_end(state);
		}

		if (at_word(state, "scope")) {
			status = parse_scope(state);
			if (status != 0)
				return status;

			return expect_end(state);
		}

		if (at_word(state, "slot")) {
			status = parse_slot(state);
			if (status != 0)
				return status;

			return expect_end(state);
		}

		if (at_word(state, "omp")) {
			status = parse_omp_region(state);
			if (status != 0)
				return status;

			return expect_end(state);
		}

		if (character == 'b' && is_digit(peek_at(state, 1)))
			return parse_label(state);

		return parse_inst(state);
	}

	/* Outside a function: layouts, objects, declarations and functions. */
	state->items++;
	if (at_word(state, "agg")) {
		status = parse_agg(state);
		if (status != 0)
			return status;

		return expect_end(state);
	}

	if (at_word(state, "object")) {
		status = parse_object(state);
		if (status != 0)
			return status;

		return expect_end(state);
	}

	if (at_word(state, "declare")) {
		status = parse_declare(state);
		if (status != 0)
			return status;

		return expect_end(state);
	}

	if (at_word(state, "func")) {
		status = parse_func_head(state);
		if (status != 0)
			return status;

		return expect_end(state);
	}

	if (at_word(state, "asm")) {
		status = parse_asm(state);
		if (status != 0)
			return status;

		return expect_end(state);
	}

	/* Anything else is not an item of the text form. */
	parse_error(state, "expected agg, object, declare, func or asm");
	return -1;
}

/* Reads one file-scope asm line: asm "text". */
static int
parse_asm(
	struct parse_state *state)
{
	int status;

	/* The word, then the quoted text with its escapes decoded. */
	status = expect_word(state, "asm");
	if (status != 0)
		return status;

	zc_buf_reset(&state->string);
	status = parse_string(state, &state->string);
	if (status != 0)
		return status;

	/* Adds the text to the module, after the ones read before it. */
	ir_module_add_asm(state->module, (const char *)state->string.data, state->string.length);

	/* Succeeded: the text is in the module. */
	return 0;
}

/* Reads an aggregate layout definition. */
static int
parse_agg(
	struct parse_state *state)
{
	unsigned long number;
	uint64_t size;
	uint64_t align;
	uint64_t abi_align;
	uint64_t offset;
	uint64_t bit_bytes;
	unsigned flags;
	struct zc_vec leaves;
	struct ir_agg_leaf *leaf;
	enum ir_type type;
	const struct ir_agg **slot;
	const struct ir_agg *agg;
	int status;

	/* Reads the keyword and the layout's number, which must follow the earlier ones. */
	status = expect_word(state, "agg");
	if (status != 0)
		return status;

	skip_blanks(state);
	if (peek(state) != 'A') {
		parse_error(state, "expected a layout name such as A0");
		return -1;
	}

	state->position++;
	status = parse_decimal_number(state, &number);
	if (status != 0)
		return status;

	if (number != state->aggs.count) {
		error_format(state, "layout A%lu is out of order; A%lu is next", number, (unsigned long)state->aggs.count);
		return -1;
	}

	/* The size and the alignment. */
	status = expect_word(state, "size");
	if (status != 0)
		return status;

	status = parse_uint(state, &size);
	if (status != 0)
		return status;

	status = expect_word(state, "align");
	if (status != 0)
		return status;

	status = parse_uint(state, &align);
	if (status != 0)
		return status;

	if (align > 0xFFFFFFFFUL) {
		parse_error(state, "alignment out of range");
		return -1;
	}

	/* The alignment of the calling conventions, written only when it differs from the object's. */
	abi_align = align;
	if (at_word(state, "abi")) {
		expect_word(state, "abi");
		status = parse_uint(state, &abi_align);
		if (status != 0)
			return status;

		if (abi_align > 0xFFFFFFFFUL) {
			parse_error(state, "alignment out of range");
			return -1;
		}
	}

	/* The flags and the leaves. */
	flags = 0;
	if (at_word(state, "complex")) {
		expect_word(state, "complex");
		flags |= IR_AGG_COMPLEX;
	}

	if (at_word(state, "union")) {
		expect_word(state, "union");
		flags |= IR_AGG_UNION;
	}

	zc_vec_init(&leaves, sizeof(struct ir_agg_leaf));
	if (at_word(state, "leaves")) {
		expect_word(state, "leaves");
		for (;;) {
			skip_blanks(state);
			if (at_end(state))
				break;

			status = parse_uint(state, &offset);
			if (status != 0) {
				zc_vec_free(&leaves);
				return status;
			}

			status = expect_char(state, ':');
			if (status != 0) {
				zc_vec_free(&leaves);
				return status;
			}

			status = parse_type_word(state, 0, 0, &type);
			if (status != 0) {
				zc_vec_free(&leaves);
				return status;
			}

			/* A bit-field's leaf ends in /bytes: 1 to 8 bytes of an integer type, inside the layout. */
			bit_bytes = 0;
			if (peek(state) == '/') {
				state->position++;
				status = parse_uint(state, &bit_bytes);
				if (status != 0) {
					zc_vec_free(&leaves);
					return status;
				}

				if (bit_bytes == 0 || bit_bytes > 8 || !ir_type_is_int(type) || offset + bit_bytes > size) {
					parse_error(state, "bit-field leaf out of range");
					zc_vec_free(&leaves);
					return -1;
				}
			}

			leaf = zc_vec_push(&leaves);
			leaf->offset = offset;
			leaf->type = type;
			leaf->bit_bytes = (unsigned)bit_bytes;
		}
	}

	/* Makes the layout and records its flags and calling alignment, which the construction function does not take. */
	agg = ir_agg_new(state->module, size, (unsigned)align, (unsigned)leaves.count, leaves.items);
	((struct ir_agg *)agg)->flags = flags;
	((struct ir_agg *)agg)->abi_align = (unsigned)abi_align;
	slot = zc_vec_push(&state->aggs);
	*slot = agg;
	zc_vec_free(&leaves);

	/* Succeeded: the layout is numbered. */
	return 0;
}

/* Reads an object definition and its body. */
static int
parse_object(
	struct parse_state *state)
{
	uint32_t index;
	struct ir_symbol *symbol;
	uint64_t size;
	uint64_t align;
	int status;

	/* The keyword and the name; the first pass stops here after making the symbol. */
	status = expect_word(state, "object");
	if (status != 0)
		return status;

	status = parse_symbol_ref(state, 0, IR_SYM_OBJECT, &index);
	if (status != 0)
		return status;

	if (state->pass == 0)
		return 0;

	symbol = ir_symbol_at(state->module, index);
	if (symbol->defined) {
		error_format(state, "object $%s is defined twice", symbol->name);
		return -1;
	}

	/* The size, the alignment, the linkage and the attributes. */
	status = expect_word(state, "size");
	if (status != 0)
		return status;

	status = parse_uint(state, &size);
	if (status != 0)
		return status;

	status = expect_word(state, "align");
	if (status != 0)
		return status;

	status = parse_uint(state, &align);
	if (status != 0)
		return status;

	if (align > 0xFFFFFFFFUL) {
		parse_error(state, "alignment out of range");
		return -1;
	}

	status = parse_linkage(state, symbol);
	if (status != 0)
		return status;

	state->saves_all = 0;
	state->inline_mode_word = IR_INLINE_DEFAULT;
	state->returns_twice = 0;
	state->msabi = 0;
	state->regparm = 0;
	status = parse_attrs(state, symbol);
	if (status != 0)
		return status;

	if (state->saves_all) {
		parse_error(state, "saves_all belongs to a function with a body");
		return -1;
	}

	status = reject_inline_words(state);
	if (status != 0)
		return status;

	/* Gives the object its image: a zero-filled one, or a body of bytes and pointers. */
	state->data = ir_data_new(state->module, index, size, (unsigned)align);
	if (at_word(state, "zero")) {
		expect_word(state, "zero");
		return 0;
	}

	status = expect_char(state, '{');
	if (status != 0)
		return status;

	state->object = symbol;
	state->filled = 0;

	/* Succeeded: the body lines follow. */
	return 0;
}

/* Reads one bytes or ptr line of an object body. */
static int
parse_object_body_line(
	struct parse_state *state,
	struct ir_symbol *symbol,
	uint64_t *filled)
{
	int character;
	int high;
	int low;
	uint64_t pointer_size;
	uint32_t target;
	int64_t addend;
	int status;
	const char *name;
	size_t name_length;

	pointer_size = state->module->target->size[ZC_CT_POINTER];
	character = peek(state);

	/* The closing brace checks that the lines filled the object exactly. */
	if (character == '}') {
		state->position++;
		if (*filled != symbol->size) {
			error_format(state, "object $%s body is %lu bytes, its size is %lu", symbol->name, (unsigned long)*filled, (unsigned long)symbol->size);
			return -1;
		}

		state->object = NULL;
		return 0;
	}

	/* A bytes line: pairs of hexadecimal digits. */
	if (at_word(state, "bytes")) {
		expect_word(state, "bytes");
		for (;;) {
			skip_blanks(state);
			if (at_end(state))
				break;

			high = peek(state);
			low = peek_at(state, 1);
			if (!is_hex_digit(high) || !is_hex_digit(low) || is_word_char(peek_at(state, 2))) {
				parse_error(state, "expected two hexadecimal digits for a byte");
				return -1;
			}

			if (*filled >= symbol->size) {
				parse_error(state, "object body is longer than its size");
				return -1;
			}

			/* Converts the two digits into one byte. */
			if (high >= 'a')
				high = high - 'a' + 10;
			else if (high >= 'A')
				high = high - 'A' + 10;
			else
				high = high - '0';

			if (low >= 'a')
				low = low - 'a' + 10;
			else if (low >= 'A')
				low = low - 'A' + 10;
			else
				low = low - '0';

			zc_buf_putc(&state->data->bytes, high * 16 + low);
			state->position += 2;
			(*filled)++;
		}

		return 0;
	}

	/* A ptr line: a pointer slot that holds the address of a symbol plus an addend. */
	if (at_word(state, "ptr")) {
		expect_word(state, "ptr");
		status = parse_name(state, '$', &name, &name_length);
		if (status != 0)
			return status;

		status = lookup_symbol(state, name, name_length, &target);
		if (status != 0)
			return status;

		addend = 0;
		if (peek(state) == '+' || peek(state) == '-') {
			status = parse_term(state, &addend);
			if (status != 0)
				return status;
		}

		if (symbol->size - *filled < pointer_size) {
			parse_error(state, "pointer does not fit in the object body");
			return -1;
		}

		zc_buf_zero(&state->data->bytes, (size_t)pointer_size);
		ir_data_add_reloc(state->module, state->data, *filled, target, addend);
		*filled += pointer_size;
		return 0;
	}

	/* Nothing else may appear in an object body. */
	parse_error(state, "expected bytes, ptr or } in an object body");
	return -1;
}

/* Reads a declaration of an external function or object. */
static int
parse_declare(
	struct parse_state *state)
{
	uint32_t index;
	struct ir_symbol *symbol;
	enum ir_symbol_kind kind;
	int status;

	/* The keyword and whether it is a function or an object. */
	status = expect_word(state, "declare");
	if (status != 0)
		return status;

	if (at_word(state, "func")) {
		expect_word(state, "func");
		kind = IR_SYM_FUNCTION;
	} else if (at_word(state, "object")) {
		expect_word(state, "object");
		kind = IR_SYM_OBJECT;
	} else {
		parse_error(state, "expected func or object after declare");
		return -1;
	}

	/* The name; the first pass stops after making the symbol. */
	status = parse_symbol_ref(state, 0, kind, &index);
	if (status != 0)
		return status;

	if (state->pass == 0)
		return 0;

	/* A declaration cannot follow the definition of the same symbol. */
	symbol = ir_symbol_at(state->module, index);
	if (symbol->defined) {
		error_format(state, "$%s is declared after its definition", symbol->name);
		return -1;
	}

	state->saves_all = 0;
	state->inline_mode_word = IR_INLINE_DEFAULT;
	state->returns_twice = 0;
	state->msabi = 0;
	state->regparm = 0;
	status = parse_attrs(state, symbol);
	if (status != 0)
		return status;

	if (state->saves_all) {
		parse_error(state, "saves_all belongs to a function with a body");
		return -1;
	}

	status = reject_inline_words(state);
	if (status != 0)
		return status;

	/* Succeeded: the symbol carries its attributes. */
	return 0;
}

/* Reads a function head with its parameters and return type. */
static int
parse_func_head(
	struct parse_state *state)
{
	uint32_t index;
	struct ir_symbol *symbol;
	struct zc_vec params;
	struct parse_head_param *param;
	const struct ir_agg *ret_agg;
	enum ir_type ret_type;
	enum ir_type type;
	int variadic;
	unsigned long number;
	unsigned position;
	unsigned long slot_number;
	struct ir_func *func;
	const struct ir_param *parameter;
	unsigned char *state_entry;
	int status;

	/* The keyword and the name; the first pass stops after making the symbol. */
	status = expect_word(state, "func");
	if (status != 0)
		return status;

	status = parse_symbol_ref(state, 0, IR_SYM_FUNCTION, &index);
	if (status != 0)
		return status;

	if (state->pass == 0)
		return 0;

	symbol = ir_symbol_at(state->module, index);
	if (symbol->defined) {
		error_format(state, "function $%s is defined twice", symbol->name);
		return -1;
	}

	/* The linkage, the attributes and the opening parenthesis. */
	status = parse_linkage(state, symbol);
	if (status != 0)
		return status;

	state->saves_all = 0;
	state->inline_mode_word = IR_INLINE_DEFAULT;
	state->returns_twice = 0;
	state->msabi = 0;
	state->regparm = 0;
	status = parse_attrs(state, symbol);
	if (status != 0)
		return status;

	status = expect_char(state, '(');
	if (status != 0)
		return status;

	/* The parameters up to the closing parenthesis, kept until the return type is known. */
	zc_vec_init(&params, sizeof(struct parse_head_param));
	variadic = 0;
	skip_blanks(state);
	if (peek(state) != ')') {
		for (;;) {
			skip_blanks(state);
			if (peek(state) == '.' && peek_at(state, 1) == '.' && peek_at(state, 2) == '.') {
				state->position += 3;
				variadic = 1;
				break;
			}

			status = parse_type_word(state, 0, 1, &type);
			if (status != 0) {
				zc_vec_free(&params);
				return status;
			}

			param = zc_vec_push(&params);
			param->type = type;
			if (type == IR_BLK) {
				status = parse_agg_ref(state, &param->agg);
				if (status != 0) {
					zc_vec_free(&params);
					return status;
				}

				skip_blanks(state);
				if (peek(state) != 's') {
					parse_error(state, "expected a slot name such as s0");
					zc_vec_free(&params);
					return -1;
				}

				state->position++;
			} else {
				skip_blanks(state);
				if (peek(state) != 'v') {
					parse_error(state, "expected a register name such as v1");
					zc_vec_free(&params);
					return -1;
				}

				state->position++;
			}

			status = parse_decimal_number(state, &number);
			if (status != 0) {
				zc_vec_free(&params);
				return status;
			}

			param->number = number;
			if (!accept_char(state, ','))
				break;
		}
	}

	status = expect_char(state, ')');
	if (status != 0) {
		zc_vec_free(&params);
		return status;
	}

	/* The arrow and the return type. */
	skip_blanks(state);
	if (peek(state) != '-' || peek_at(state, 1) != '>') {
		parse_error(state, "expected -> before the return type");
		zc_vec_free(&params);
		return -1;
	}

	state->position += 2;
	status = parse_type_word(state, 1, 1, &ret_type);
	if (status != 0) {
		zc_vec_free(&params);
		return status;
	}

	ret_agg = NULL;
	if (ret_type == IR_BLK) {
		status = parse_agg_ref(state, &ret_agg);
		if (status != 0) {
			zc_vec_free(&params);
			return status;
		}
	}

	status = expect_char(state, '{');
	if (status != 0) {
		zc_vec_free(&params);
		return status;
	}

	/*
	 * Makes the function and its parameters, which keep the register and
	 * slot numbers the text gave them.  The numbers rise; the numbers
	 * between two parameters are made room for, because the body names
	 * them later (a register by its first use or definition, a slot by
	 * its own line).
	 */
	func = ir_func_new(state->module, index, ret_type, ret_agg, variadic);
	func->saves_all_callee_saved = state->saves_all;
	func->inline_mode = (enum ir_inline_mode)state->inline_mode_word;
	func->calls_returns_twice = state->returns_twice;
	if (state->msabi)
		func->call_conv = IR_CC_MS_X64;
	else if (state->regparm != 0)
		func->call_conv = (enum ir_call_conv)(IR_CC_REGPARM1 + state->regparm - 1U);

	zc_vec_truncate(&state->slot_state, 0);
	for (position = 0;
	     position < params.count;
	     position++) {
		param = zc_vec_at(&params, position);
		if (param->type == IR_BLK) {
			slot_number = func->slots.count;
			if (param->number < slot_number || param->number - slot_number > PARSE_MAX_GAP) {
				error_format(state, "aggregate parameter slot must be s%lu or a larger number", slot_number);
				zc_vec_free(&params);
				return -1;
			}

			while (func->slots.count < param->number) {
				ir_slot_new(func, 1, 1, NULL);
				state_entry = zc_vec_push(&state->slot_state);
				*state_entry = PARSE_SLOT_PENDING;
			}

			ir_param_add(func, IR_BLK, param->agg);
			state_entry = zc_vec_push(&state->slot_state);
			*state_entry = PARSE_SLOT_PARAM;
		} else {
			if (param->number <= (unsigned long)func->vreg_count || param->number - func->vreg_count > PARSE_MAX_GAP) {
				error_format(state, "parameter register must be v%lu or a larger number", (unsigned long)func->vreg_count + 1);
				zc_vec_free(&params);
				return -1;
			}

			while ((unsigned long)func->vreg_count + 1 < param->number)
				ir_vreg_new(func, IR_I32);

			ir_param_add(func, param->type, NULL);
		}
	}

	zc_vec_free(&params);

	/* Starts the body: a builder with no block yet, and a table that says which registers are defined (the parameters) and which are not named yet. */
	state->func = func;
	state->in_func = 1;
	state->label_count = 0;
	state->param_slots = (unsigned)func->slots.count;
	ir_builder_init(&state->builder, state->module, func);
	zc_vec_truncate(&state->vreg_state, 0);
	for (position = 0;
	     position <= func->vreg_count;
	     position++) {
		state_entry = zc_vec_push(&state->vreg_state);
		*state_entry = PARSE_VREG_UNTYPED;
	}

	for (position = 0;
	     position < func->params.count;
	     position++) {
		parameter = zc_vec_at(&func->params, position);
		if (parameter->type == IR_BLK)
			continue;

		state_entry = zc_vec_at(&state->vreg_state, parameter->vreg);
		*state_entry = PARSE_VREG_DEFINED;
	}

	/* Succeeded: the body lines follow. */
	return 0;
}

/* Reads the line of a scope: "scope N parent P". */
static int
parse_scope(
	struct parse_state *state)
{
	uint64_t number;
	uint64_t parent;
	int status;

	status = expect_word(state, "scope");
	if (status != 0)
		return status;

	status = parse_uint(state, &number);
	if (status != 0)
		return status;

	status = expect_word(state, "parent");
	if (status != 0)
		return status;

	status = parse_uint(state, &parent);
	if (status != 0)
		return status;

	/* Scopes are numbered in order, and a parent comes before its children. */
	if (number != state->func->scopes.count) {
		error_format(state, "scope %lu is out of order; %lu is next", (unsigned long)number, (unsigned long)state->func->scopes.count);
		return -1;
	}

	if (parent >= number) {
		parse_error(state, "a scope's parent has a lower number");
		return -1;
	}

	ir_scope_new(state->func, (uint32_t)parent);

	/* Succeeded: the scope is made. */
	return 0;
}

/* Reads the "scope N" of a slot or a call, which names a scope made before; 0 when the line has none. */
static int
parse_scope_mark(
	struct parse_state *state,
	uint32_t *scope)
{
	uint64_t number;
	int status;
	int present;

	/* Without the word the thing is in the root. */
	*scope = 0;
	present = at_word(state, "scope");
	if (present == 0)
		return 0;

	status = expect_word(state, "scope");
	if (status != 0)
		return status;

	status = parse_uint(state, &number);
	if (status != 0)
		return status;

	if (number >= state->func->scopes.count) {
		error_format(state, "there is no scope %lu", (unsigned long)number);
		return -1;
	}

	*scope = (uint32_t)number;

	/* Succeeded: the scope was read. */
	return 0;
}

/* Reads a slot definition. */
static int
parse_slot(
	struct parse_state *state)
{
	unsigned long number;
	uint64_t size;
	uint64_t align;
	struct ir_slot *slot;
	unsigned char *entry;
	const char *name;
	uint32_t made;
	uint32_t scope;
	int taken;
	int status;
	int has_name;

	/* The keyword and the slot's number. */
	status = expect_word(state, "slot");
	if (status != 0)
		return status;

	skip_blanks(state);
	if (peek(state) != 's') {
		parse_error(state, "expected a slot name such as s0");
		return -1;
	}

	state->position++;
	status = parse_decimal_number(state, &number);
	if (status != 0)
		return status;

	/* The size, the alignment and whether the address escapes. */
	status = expect_word(state, "size");
	if (status != 0)
		return status;

	status = parse_uint(state, &size);
	if (status != 0)
		return status;

	status = expect_word(state, "align");
	if (status != 0)
		return status;

	status = parse_uint(state, &align);
	if (status != 0)
		return status;

	if (align > 0xFFFFFFFFUL) {
		parse_error(state, "alignment out of range");
		return -1;
	}

	if (at_word(state, "taken")) {
		expect_word(state, "taken");
		taken = 1;
	} else if (at_word(state, "local")) {
		expect_word(state, "local");
		taken = 0;
	} else {
		parse_error(state, "expected taken or local");
		return -1;
	}

	status = parse_scope_mark(state, &scope);
	if (status != 0)
		return status;

	/* An optional name, copied into the module because the slot keeps only the pointer. */
	name = NULL;
	has_name = 0;
	skip_blanks(state);
	if (peek(state) == '"') {
		zc_buf_reset(&state->string);
		status = parse_string(state, &state->string);
		if (status != 0)
			return status;

		name = zc_arena_strndup(&state->module->arena, (const char *)state->string.data, state->string.length);
		has_name = 1;
	}

	/*
	 * A slot the head made is completed: an aggregate parameter's must have
	 * the size of its layout and at least its alignment, and takes the line's
	 * alignment; room made between parameters takes the line's values.
	 */
	if (number < state->param_slots) {
		slot = ir_slot_at(state->func, (uint32_t)number);
		entry = zc_vec_at(&state->slot_state, number);
		if (*entry == PARSE_SLOT_PARAM) {
			if (slot->size != size || align < slot->align || !taken) {
				parse_error(state, "slot does not agree with its aggregate parameter");
				return -1;
			}

			slot->align = (unsigned)align;
			*entry = PARSE_SLOT_MADE;
		} else if (*entry == PARSE_SLOT_PENDING) {
			slot->size = size;
			slot->align = (unsigned)align;
			slot->address_taken = taken;
			*entry = PARSE_SLOT_MADE;
		} else {
			error_format(state, "slot s%lu is defined twice", number);
			return -1;
		}

		slot->scope = scope;
		if (has_name)
			slot->name = name;

		return 0;
	}

	if (number != state->func->slots.count) {
		error_format(state, "slot s%lu is out of order; s%lu is next", number, (unsigned long)state->func->slots.count);
		return -1;
	}

	made = ir_slot_new(state->func, size, (unsigned)align, name);
	slot = ir_slot_at(state->func, made);
	slot->address_taken = taken;
	slot->scope = scope;

	/* Succeeded: the slot is made. */
	return 0;
}

/*
 * Reads the line of an OpenMP region: "omp parallel r0 parent - blocks
 * [b3,b10) slots [s4,s8) vregs [v20,v56) nthreads v3 if - flags 0".
 *
 * The ranges are only numbers; they name no block, slot or register, so the
 * reader makes none of them (verification checks that the ranges are
 * sound).
 */
static int
parse_omp_region(
	struct parse_state *state)
{
	struct ir_omp_region region;
	struct ir_omp_region *stored;
	unsigned long number;
	unsigned long parent;
	uint64_t flags;
	int status;

	memset(&region, 0, sizeof(region));

	/* The keyword; the line comes before the first block label. */
	status = expect_word(state, "omp");
	if (status != 0)
		return status;

	if (state->label_count != 0) {
		parse_error(state, "omp region line after a block label");
		return -1;
	}

	/* The kind: only parallel has a text form. */
	if (!at_word(state, "parallel")) {
		parse_error(state, "expected parallel");
		return -1;
	}

	expect_word(state, "parallel");
	region.kind = IR_OMP_PARALLEL;

	/* The region's number, which follows the earlier ones. */
	skip_blanks(state);
	if (peek(state) != 'r') {
		parse_error(state, "expected a region name such as r0");
		return -1;
	}

	state->position++;
	status = parse_decimal_number(state, &number);
	if (status != 0)
		return status;

	if (number != (unsigned long)state->func->omp_regions.count) {
		parse_error(state, "region number out of order");
		return -1;
	}

	/* The parent: "-" or an earlier region. */
	status = expect_word(state, "parent");
	if (status != 0)
		return status;

	skip_blanks(state);
	region.parent = IR_NONE;
	if (peek(state) == 'r') {
		state->position++;
		status = parse_decimal_number(state, &parent);
		if (status != 0)
			return status;

		if (parent >= number) {
			parse_error(state, "parent region must come before");
			return -1;
		}

		region.parent = (uint32_t)parent;
	} else if (peek(state) == '-') {
		state->position++;
	} else {
		parse_error(state, "expected a parent region name or -");
		return -1;
	}

	/* The three ranges. */
	status = parse_omp_range(state, "blocks", 'b', &region.block_begin, &region.block_end);
	if (status != 0)
		return status;

	status = parse_omp_range(state, "slots", 's', &region.slot_begin, &region.slot_end);
	if (status != 0)
		return status;

	status = parse_omp_range(state, "vregs", 'v', &region.vreg_begin, &region.vreg_end);
	if (status != 0)
		return status;

	/* The clause operands and the flags. */
	status = expect_word(state, "nthreads");
	if (status != 0)
		return status;

	status = parse_omp_operand(state, &region.num_threads);
	if (status != 0)
		return status;

	status = expect_word(state, "if");
	if (status != 0)
		return status;

	status = parse_omp_operand(state, &region.if_value);
	if (status != 0)
		return status;

	status = expect_word(state, "flags");
	if (status != 0)
		return status;

	status = parse_uint(state, &flags);
	if (status != 0)
		return status;

	if (flags > 0xFFFFFFFFUL) {
		parse_error(state, "flags out of range");
		return -1;
	}

	region.flags = (unsigned)flags;

	/* Keeps the description; the clauses a parallel region lacks stay none. */
	zc_vec_init(&region.copies, sizeof(struct ir_omp_copy));
	stored = zc_vec_push(&state->func->omp_regions);
	*stored = region;

	/* Succeeded: the region is kept. */
	return 0;
}

/* Reads " word [Lbegin,Lend)" as numbers; the end may be "-" for a region not closed. */
static int
parse_omp_range(
	struct parse_state *state,
	const char *word,
	char letter,
	uint32_t *begin,
	uint32_t *end)
{
	unsigned long number;
	int status;

	/* The word, the bracket and the begin number. */
	status = expect_word(state, word);
	if (status != 0)
		return status;

	status = expect_char(state, '[');
	if (status != 0)
		return status;

	status = expect_char(state, letter);
	if (status != 0)
		return status;

	status = parse_decimal_number(state, &number);
	if (status != 0)
		return status;

	*begin = (uint32_t)number;

	/* The end number, or "-". */
	status = expect_char(state, ',');
	if (status != 0)
		return status;

	if (accept_char(state, '-')) {
		*end = IR_NONE;
	} else {
		status = expect_char(state, letter);
		if (status != 0)
			return status;

		status = parse_decimal_number(state, &number);
		if (status != 0)
			return status;

		*end = (uint32_t)number;
	}

	/* The closing parenthesis. */
	status = expect_char(state, ')');
	if (status != 0)
		return status;

	/* Succeeded: the range is read. */
	return 0;
}

/* Reads a clause operand of a region: "-" for none, else an i32 operand. */
static int
parse_omp_operand(
	struct parse_state *state,
	struct ir_operand *operand)
{
	int status;

	/* A "-" that no digit follows is no operand. */
	skip_blanks(state);
	if (peek(state) == '-' && !is_digit(peek_at(state, 1))) {
		state->position++;
		memset(operand, 0, sizeof(*operand));
		return 0;
	}

	/* Anything else is read like an instruction operand of type i32. */
	status = parse_operand(state, IR_I32, operand);

	/* Passes the outcome on. */
	return status;
}

/* Reads a block label and starts the block. */
static int
parse_label(
	struct parse_state *state)
{
	unsigned long number;
	struct ir_block *block;
	int status;

	/* The label is b, its number and a colon, and numbers rise one at a time. */
	state->position++;
	status = parse_decimal_number(state, &number);
	if (status != 0)
		return status;

	status = expect_char(state, ':');
	if (status != 0)
		return status;

	if (number != state->label_count) {
		error_format(state, "label b%lu is out of order; b%lu is next", number, (unsigned long)state->label_count);
		return -1;
	}

	/* Makes the block, if an earlier branch did not, and makes it the place instructions go. */
	block = block_map(state, number);
	if (block == NULL)
		return -1;

	ir_builder_set_block(&state->builder, block);
	state->label_count++;

	/* Succeeded: nothing else may follow the label on its line. */
	return expect_end(state);
}

/* Reads one instruction. */
static int
parse_inst(
	struct parse_state *state)
{
	struct ir_inst draft;
	struct ir_inst *inst;
	enum ir_op op;
	enum ir_cond cond;
	enum ir_type type;
	enum ir_type from;
	enum ir_type expected;
	unsigned long result_number;
	int has_result;
	uint64_t value;
	unsigned long slot_number;
	int status;

	value = 0;
	slot_number = 0;

	/* An instruction needs a block to go into: after a label and before a terminator. */
	if (state->builder.block == NULL) {
		parse_error(state, "instruction outside a block (no label before it, or it follows a terminator)");
		return -1;
	}

	memset(&draft, 0, sizeof(draft));

	/* An optional result register: v, a number and an equals sign. */
	has_result = 0;
	result_number = 0;
	skip_blanks(state);
	if (peek(state) == 'v' && is_digit(peek_at(state, 1))) {
		state->position++;
		status = parse_decimal_number(state, &result_number);
		if (status != 0)
			return status;

		status = expect_char(state, '=');
		if (status != 0)
			return status;

		has_result = 1;
	}

	/* The operation with its condition and types. */
	cond = IR_EQ;
	type = IR_VOID;
	from = IR_VOID;
	status = parse_opcode(state, &op, &cond, &type, &from);
	if (status != 0)
		return status;

	draft.op = op;
	draft.cond = cond;
	draft.from_type = from;
	draft.type = fixed_type_of(op, type, ir_pointer_type(state->module));

	/* Whether the operation has a result must agree with the text. */
	expected = result_type_of(op, type, ir_pointer_type(state->module));
	if (expected == IR_VOID && has_result) {
		parse_error(state, "this operation gives no result");
		return -1;
	}

	if (expected != IR_VOID && !has_result) {
		parse_error(state, "this operation needs a result register");
		return -1;
	}

	if (has_result) {
		draft.result = vreg_map(state, result_number, expected, 1);
		if (draft.result == 0)
			return -1;
	}

	/* The operands, in the form of the operation's class. */
	switch (op) {
	case IR_COPY:
		status = parse_operand(state, type, &draft.a[0]);
		break;

	case IR_CONST:
		status = parse_const_value(state, &draft);
		break;

	case IR_SLOTADDR:
		skip_blanks(state);
		if (peek(state) != 's') {
			parse_error(state, "expected a slot name such as s0");
			return -1;
		}

		state->position++;
		status = parse_decimal_number(state, &slot_number);
		draft.slot = (uint32_t)slot_number;
		break;

	case IR_GLOBALADDR:
		status = parse_operand(state, ir_pointer_type(state->module), &draft.a[0]);
		if (status == 0 && draft.a[0].kind != IR_OPD_GLOBAL) {
			parse_error(state, "globaladdr needs a symbol");
			return -1;
		}

		break;

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_MULHU:
	case IR_MULHS:
	case IR_ROTL:
	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_ICMP:
	case IR_FCMP:
		status = parse_operand(state, type, &draft.a[0]);
		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_operand(state, type, &draft.a[1]);

		break;

	case IR_NEG:
	case IR_NOT:
	case IR_FNEG:
		status = parse_operand(state, type, &draft.a[0]);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		status = parse_operand(state, from, &draft.a[0]);
		break;

	case IR_LOAD:
		status = parse_address(state, &draft.a[0], &draft.offset);
		if (status == 0)
			status = parse_align(state, &draft.align);

		break;

	case IR_STORE:
		status = parse_address(state, &draft.a[0], &draft.offset);
		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_operand(state, type, &draft.a[1]);

		if (status == 0)
			status = parse_align(state, &draft.align);

		break;

	case IR_MEMCPY:
	case IR_MEMSET:
		status = parse_bracketed(state, &draft.a[0]);
		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0 && op == IR_MEMCPY)
			status = parse_bracketed(state, &draft.a[1]);
		else if (status == 0)
			status = parse_operand(state, IR_I32, &draft.a[1]);

		if (status == 0)
			status = expect_word(state, "size");

		if (status == 0)
			status = parse_uint(state, &value);

		if (status == 0) {
			draft.size = value;
			status = parse_align(state, &draft.align);
		}

		break;

	case IR_ALLOCA:
		status = parse_operand(state, ir_pointer_type(state->module), &draft.a[0]);
		if (status == 0)
			status = parse_align(state, &draft.align);

		state->func->calls_alloca = 1;
		break;

	case IR_STACKSAVE:
		state->func->calls_alloca = 1;
		status = 0;
		break;

	case IR_FRAMEADDR:
	case IR_RETADDR:
		status = 0;
		break;

	case IR_STACKRESTORE:
		status = parse_operand(state, ir_pointer_type(state->module), &draft.a[0]);
		state->func->calls_alloca = 1;
		break;

	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
	case IR_FENCE:
		status = parse_atomic(state, &draft);
		break;

	case IR_CALL:
		status = parse_call(state, &draft);
		break;

	case IR_ASM:
		status = parse_asm_inst(state, &draft);
		break;

	case IR_VASTART:
	case IR_VAEND:
		status = parse_bracketed(state, &draft.a[0]);
		break;

	case IR_VAARG:
		if (type == IR_BLK) {
			status = parse_agg_ref(state, &draft.agg);
			if (status == 0)
				status = parse_bracketed(state, &draft.a[0]);

			if (status == 0)
				status = expect_char(state, ',');

			if (status == 0)
				status = parse_bracketed(state, &draft.a[1]);
		} else {
			status = parse_bracketed(state, &draft.a[0]);
		}

		break;

	case IR_VACOPY:
		status = parse_bracketed(state, &draft.a[0]);
		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_bracketed(state, &draft.a[1]);

		break;

	case IR_BR:
		status = parse_operand(state, IR_I32, &draft.a[0]);
		if (status == 0 && draft.a[0].kind != IR_OPD_BLOCK) {
			parse_error(state, "br needs a block");
			return -1;
		}

		break;

	case IR_CBR:
		status = parse_operand(state, IR_I32, &draft.a[0]);
		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_operand(state, IR_I32, &draft.a[1]);

		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_operand(state, IR_I32, &draft.a[2]);

		if (status == 0 && (draft.a[1].kind != IR_OPD_BLOCK || draft.a[2].kind != IR_OPD_BLOCK)) {
			parse_error(state, "cbr needs two blocks");
			return -1;
		}

		break;

	case IR_SWITCH:
		status = parse_operand(state, type, &draft.a[0]);
		if (status == 0)
			status = parse_switch(state, &draft);

		break;

	case IR_RET:
		/* A return with a value has an operand; one without ends the line (or goes straight to the trailers). */
		skip_blanks(state);
		status = 0;
		if (!at_end(state) && peek(state) != '@') {
			if (state->func->ret_type == IR_VOID) {
				parse_error(state, "a void function returns no value");
				return -1;
			}

			if (state->func->ret_type == IR_BLK)
				status = parse_operand(state, ir_pointer_type(state->module), &draft.a[0]);
			else
				status = parse_operand(state, state->func->ret_type, &draft.a[0]);
		}

		break;

	case IR_UNREACHABLE:
		status = 0;
		if (state->trap_marker)
			draft.flags |= IR_FLAG_TRAP;

		break;

	default:
		parse_error(state, "unknown operation");
		return -1;
	}

	if (status != 0)
		return status;

	/* The marks after the operands: volatile and the source position. */
	status = parse_trailers(state, &draft);
	if (status != 0)
		return status;

	status = expect_end(state);
	if (status != 0)
		return status;

	/* Appends the finished instruction; a terminator closes the block. */
	inst = ir_emit(&state->builder, draft.op, draft.type);
	*inst = draft;

	/* Succeeded: the instruction is in the block. */
	return 0;
}

/* Reads an opcode with its condition and types. */
static int
parse_opcode(
	struct parse_state *state,
	enum ir_op *op,
	enum ir_cond *cond,
	enum ir_type *type,
	enum ir_type *from)
{
	const char *token;
	size_t token_length;
	const char *rest;
	size_t rest_length;
	const char *segment;
	size_t segment_length;
	unsigned candidate;
	unsigned best;
	size_t best_length;
	size_t name_length;
	const char *name;
	unsigned index;
	int found;
	int first;
	int allow_void;
	int allow_blk;

	/* The opcode is one token of lower case letters, digits, underscores and dots. */
	skip_blanks(state);
	token = state->text + state->position;
	token_length = 0;
	while (peek(state) == '_' || peek(state) == '.' || is_word_char(peek(state))) {
		state->position++;
		token_length++;
	}

	if (token_length == 0) {
		parse_error(state, "expected an operation");
		return -1;
	}

	/* The longest operation name that the token starts with, up to a dot or the end. */
	best = 0;
	best_length = 0;
	for (candidate = 0;
	     candidate <= (unsigned)IR_UNREACHABLE;
	     candidate++) {
		name = ir_op_name((enum ir_op)candidate);
		name_length = strlen(name);
		if (name_length > token_length || memcmp(token, name, name_length) != 0)
			continue;

		if (name_length != token_length && token[name_length] != '.')
			continue;

		if (name_length > best_length) {
			best = candidate;
			best_length = name_length;
		}
	}

	if (best_length == 0) {
		error_format(state, "unknown operation '%.*s'", (int)(token_length < 24 ? token_length : 24), token);
		return -1;
	}

	*op = (enum ir_op)best;
	*cond = IR_EQ;
	*type = IR_VOID;
	*from = IR_VOID;
	rest = token + best_length;
	rest_length = token_length - best_length;

	/* The words after the name, by the operation's class. */
	first = next_segment(&rest, &rest_length, &segment, &segment_length);
	switch (*op) {
	case IR_ICMP:
	case IR_FCMP:
		/* A condition, then the operands' type. */
		found = 0;
		for (index = 0;
		     first && index < 16;
		     index++) {
			name = ir_cond_name((enum ir_cond)index);
			if (strlen(name) == segment_length && memcmp(name, segment, segment_length) == 0) {
				*cond = (enum ir_cond)index;
				found = 1;
			}
		}

		if (!found || (*op == IR_ICMP && *cond > IR_UGE) || (*op == IR_FCMP && *cond < IR_FEQ)) {
			parse_error(state, "expected a condition of the comparison's kind");
			return -1;
		}

		first = next_segment(&rest, &rest_length, &segment, &segment_length);
		if (!first || !match_type(segment, segment_length, 0, 0, type)) {
			parse_error(state, "expected a type after the condition");
			return -1;
		}

		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		/* The result type, then the operand type. */
		if (!first || !match_type(segment, segment_length, 0, 0, type)) {
			parse_error(state, "expected the result type of the conversion");
			return -1;
		}

		first = next_segment(&rest, &rest_length, &segment, &segment_length);
		if (!first || !match_type(segment, segment_length, 0, 0, from)) {
			parse_error(state, "expected the operand type of the conversion");
			return -1;
		}

		break;

	case IR_ATOMIC_RMW:
		/* The operation of the read-modify-write, then the type. */
		found = 0;
		for (index = 0;
		     first && index < 6;
		     index++) {
			name = ir_rmw_name((enum ir_rmw_op)index);
			if (strlen(name) == segment_length && memcmp(name, segment, segment_length) == 0) {
				state->rmw_op = (enum ir_rmw_op)index;
				found = 1;
			}
		}

		if (!found) {
			parse_error(state, "expected xchg, add, sub, and, or or xor");
			return -1;
		}

		first = next_segment(&rest, &rest_length, &segment, &segment_length);
		if (!first || !match_type(segment, segment_length, 0, 0, type)) {
			parse_error(state, "expected a type");
			return -1;
		}

		break;

	case IR_FENCE:
		/* An optional .signal. */
		state->signal_fence = 0;
		if (first) {
			if (segment_length != 6 || memcmp(segment, "signal", 6) != 0) {
				parse_error(state, "expected fence or fence.signal");
				return -1;
			}

			state->signal_fence = 1;
		}

		break;

	case IR_UNREACHABLE:
		/* An optional .trap. */
		state->trap_marker = 0;
		if (first) {
			if (segment_length != 4 || memcmp(segment, "trap", 4) != 0) {
				parse_error(state, "expected unreachable or unreachable.trap");
				return -1;
			}

			state->trap_marker = 1;
		}

		break;

	case IR_COPY:
	case IR_CONST:
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_NEG:
	case IR_NOT:
	case IR_MULHU:
	case IR_MULHS:
	case IR_ROTL:
	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_LOAD:
	case IR_STORE:
	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_CMPXCHG:
	case IR_SWITCH:
	case IR_CALL:
	case IR_VAARG:
		/* A single type; a call may also give void or blk, and a va_arg may give blk. */
		allow_void = (*op == IR_CALL);
		allow_blk = (*op == IR_CALL || *op == IR_VAARG);
		if (!first || !match_type(segment, segment_length, allow_void, allow_blk, type)) {
			parse_error(state, "expected a type after the operation");
			return -1;
		}

		break;

	default:
		/* The remaining operations have no words after their name. */
		if (first) {
			parse_error(state, "this operation takes no type");
			return -1;
		}

		break;
	}

	/* Nothing may follow the words the operation uses. */
	if (next_segment(&rest, &rest_length, &segment, &segment_length)) {
		parse_error(state, "unexpected word after the operation");
		return -1;
	}

	/* Succeeded: the operation is known. */
	return 0;
}

/* Reads one operand of type. */
static int
parse_operand(
	struct parse_state *state,
	enum ir_type type,
	struct ir_operand *operand)
{
	int status;

	/* A plain operand takes an offset after a symbol name. */
	status = parse_operand_ex(state, type, 1, operand);

	/* Passes the outcome on. */
	return status;
}

/* Reads an address operand [base+offset]. */
static int
parse_address(
	struct parse_state *state,
	struct ir_operand *base,
	int64_t *offset)
{
	int64_t terms[2];
	unsigned count;
	int status;

	/* The opening bracket and the base, which does not take a symbol offset of its own. */
	status = expect_char(state, '[');
	if (status != 0)
		return status;

	status = parse_operand_ex(state, ir_pointer_type(state->module), 0, base);
	if (status != 0)
		return status;

	if (base->kind == IR_OPD_BLOCK || base->kind == IR_OPD_NONE) {
		parse_error(state, "a block is not an address");
		return -1;
	}

	/* The signed terms: with a symbol base the first is the symbol offset and the second the access offset. */
	count = 0;
	*offset = 0;
	for (;;) {
		skip_blanks(state);
		if (peek(state) != '+' && peek(state) != '-')
			break;

		if (count == 2 || (count == 1 && base->kind != IR_OPD_GLOBAL)) {
			parse_error(state, "too many offsets in an address");
			return -1;
		}

		status = parse_term(state, &terms[count]);
		if (status != 0)
			return status;

		count++;
	}

	if (count == 1)
		*offset = terms[0];

	if (count == 2) {
		base->u.global.offset = terms[0];
		*offset = terms[1];
	}

	/* The closing bracket. */
	status = expect_char(state, ']');
	if (status != 0)
		return status;

	/* Succeeded: the base and the offset are known. */
	return 0;
}

/* Reads a call: callee, arguments and marks. */
static int
parse_call(
	struct parse_state *state,
	struct ir_inst *draft)
{
	struct ir_call *call;
	struct ir_call_arg *arg;
	struct zc_vec args;
	struct ir_operand callee;
	struct ir_operand ret_address;
	const struct ir_agg *ret_agg;
	const struct ir_agg *agg;
	enum ir_type arg_type;
	enum ir_type value_type;
	uint64_t fixed;
	unsigned index;
	int variadic;
	int unprototyped;
	int msabi;
	unsigned regparm;
	uint32_t scope;
	int has_fixed;
	int status;

	/* The callee: a symbol or a register. */
	status = parse_operand(state, ir_pointer_type(state->module), &callee);
	if (status != 0)
		return status;

	if (callee.kind != IR_OPD_GLOBAL && callee.kind != IR_OPD_VREG) {
		parse_error(state, "the callee is a symbol or a register");
		return -1;
	}

	/* The argument list: a type, a layout for an aggregate, and the value. */
	status = expect_char(state, '(');
	if (status != 0)
		return status;

	zc_vec_init(&args, sizeof(struct ir_call_arg));
	skip_blanks(state);
	if (peek(state) != ')') {
		for (;;) {
			status = parse_type_word(state, 0, 1, &arg_type);
			if (status != 0) {
				zc_vec_free(&args);
				return status;
			}

			agg = NULL;
			value_type = arg_type;
			if (arg_type == IR_BLK) {
				status = parse_agg_ref(state, &agg);
				if (status != 0) {
					zc_vec_free(&args);
					return status;
				}

				value_type = ir_pointer_type(state->module);
			}

			arg = zc_vec_push(&args);
			arg->type = arg_type;
			arg->agg = agg;
			status = parse_operand(state, value_type, &arg->value);
			if (status != 0) {
				zc_vec_free(&args);
				return status;
			}

			if (!accept_char(state, ','))
				break;
		}
	}

	status = expect_char(state, ')');
	if (status != 0) {
		zc_vec_free(&args);
		return status;
	}

	/* The marks after the list, in any order. */
	variadic = 0;
	unprototyped = 0;
	msabi = 0;
	regparm = 0;
	scope = 0;
	has_fixed = 0;
	fixed = args.count;
	ret_agg = NULL;
	memset(&ret_address, 0, sizeof(ret_address));
	for (;;) {
		if (at_word(state, "fixed")) {
			expect_word(state, "fixed");
			status = parse_uint(state, &fixed);
			if (status == 0)
				status = expect_word(state, "variadic");

			if (status != 0) {
				zc_vec_free(&args);
				return status;
			}

			variadic = 1;
			has_fixed = 1;
		} else if (at_word(state, "unprototyped")) {
			expect_word(state, "unprototyped");
			unprototyped = 1;
		} else if (at_word(state, "msabi")) {
			expect_word(state, "msabi");
			msabi = 1;
		} else if (at_word(state, "regparm1")) {
			expect_word(state, "regparm1");
			regparm = 1;
		} else if (at_word(state, "regparm2")) {
			expect_word(state, "regparm2");
			regparm = 2;
		} else if (at_word(state, "regparm3")) {
			expect_word(state, "regparm3");
			regparm = 3;
		} else if (at_word(state, "ret")) {
			expect_word(state, "ret");
			status = parse_agg_ref(state, &ret_agg);
			if (status == 0)
				status = parse_bracketed(state, &ret_address);

			if (status != 0) {
				zc_vec_free(&args);
				return status;
			}
		} else if (at_word(state, "scope")) {
			status = parse_scope_mark(state, &scope);
			if (status != 0) {
				zc_vec_free(&args);
				return status;
			}
		} else {
			break;
		}
	}

	if (draft->type == IR_BLK && ret_agg == NULL) {
		parse_error(state, "a call that returns an aggregate needs ret A<n> [address]");
		zc_vec_free(&args);
		return -1;
	}

	if (draft->type != IR_BLK && ret_agg != NULL) {
		parse_error(state, "ret is only for a call that returns an aggregate");
		zc_vec_free(&args);
		return -1;
	}

	if (has_fixed && fixed > args.count) {
		parse_error(state, "fixed count is above the argument count");
		zc_vec_free(&args);
		return -1;
	}

	/* Makes the description and copies the arguments in. */
	call = ir_call_new(state->module, (unsigned)args.count);
	for (index = 0;
	     index < args.count;
	     index++)
		call->args[index] = *(struct ir_call_arg *)zc_vec_at(&args, index);

	call->callee = callee;
	call->variadic = variadic;
	call->fixed_count = (unsigned)fixed;
	call->unprototyped = unprototyped;
	if (msabi)
		call->call_conv = IR_CC_MS_X64;
	else if (regparm != 0)
		call->call_conv = (enum ir_call_conv)(IR_CC_REGPARM1 + regparm - 1U);

	call->ret_type = draft->type;
	call->ret_agg = ret_agg;
	call->ret_address = ret_address;
	call->scope = scope;
	draft->call = call;
	zc_vec_free(&args);

	/* Succeeded: the call is described. */
	return 0;
}

/* Reads a switch's case table: [value: block, ...] default block. */
static int
parse_switch(
	struct parse_state *state,
	struct ir_inst *draft)
{
	struct zc_vec cases;
	struct ir_case *entry;
	struct ir_operand target;
	struct ir_switch *table;
	uint64_t value;
	uint64_t previous;
	unsigned bits;
	unsigned index;
	int status;

	bits = ir_type_size(draft->type) * 8;

	/* The opening bracket and the cases, which must rise strictly and fit the type's width. */
	status = expect_char(state, '[');
	if (status != 0)
		return status;

	zc_vec_init(&cases, sizeof(struct ir_case));
	previous = 0;
	skip_blanks(state);
	if (peek(state) != ']') {
		for (;;) {
			status = parse_uint(state, &value);
			if (status == 0)
				status = expect_char(state, ':');

			if (status == 0)
				status = parse_operand(state, IR_I32, &target);

			if (status != 0) {
				zc_vec_free(&cases);
				return status;
			}

			if (target.kind != IR_OPD_BLOCK) {
				parse_error(state, "a case needs a block");
				zc_vec_free(&cases);
				return -1;
			}

			if (!fits_unsigned(value, bits)) {
				parse_error(state, "case value does not fit the type");
				zc_vec_free(&cases);
				return -1;
			}

			if (cases.count > 0 && value <= previous) {
				parse_error(state, "case values must rise strictly");
				zc_vec_free(&cases);
				return -1;
			}

			previous = value;
			entry = zc_vec_push(&cases);
			entry->value = value;
			entry->block = target.u.block;
			if (!accept_char(state, ','))
				break;
		}
	}

	status = expect_char(state, ']');
	if (status == 0)
		status = expect_word(state, "default");

	if (status == 0)
		status = parse_operand(state, IR_I32, &target);

	if (status != 0) {
		zc_vec_free(&cases);
		return status;
	}

	if (target.kind != IR_OPD_BLOCK) {
		parse_error(state, "the default needs a block");
		zc_vec_free(&cases);
		return -1;
	}

	/* Makes the table; the cases are already in order, so emitting it cannot meet a duplicate. */
	table = ir_switch_new(state->module, (unsigned)cases.count);
	for (index = 0;
	     index < cases.count;
	     index++)
		table->cases[index] = *(struct ir_case *)zc_vec_at(&cases, index);

	table->default_block = target.u.block;
	draft->switch_table = table;
	zc_vec_free(&cases);

	/* Succeeded: the table is built. */
	return 0;
}

/* Reads the operands and orders of an atomic operation or fence. */
static int
parse_atomic(
	struct parse_state *state,
	struct ir_inst *draft)
{
	int status;

	status = 0;

	/* Each atomic has its own operand form; the orders come last. */
	switch (draft->op) {
	case IR_ATOMIC_LOAD:
		status = parse_bracketed(state, &draft->a[0]);
		break;

	case IR_ATOMIC_STORE:
		status = parse_bracketed(state, &draft->a[0]);
		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_operand(state, draft->type, &draft->a[1]);

		break;

	case IR_ATOMIC_RMW:
		draft->rmw_op = state->rmw_op;
		status = parse_bracketed(state, &draft->a[0]);
		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_operand(state, draft->type, &draft->a[1]);

		break;

	case IR_CMPXCHG:
		status = parse_bracketed(state, &draft->a[0]);
		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_bracketed(state, &draft->a[1]);

		if (status == 0)
			status = expect_char(state, ',');

		if (status == 0)
			status = parse_operand(state, draft->type, &draft->a[2]);

		break;

	default:
		if (state->signal_fence)
			draft->flags |= IR_FLAG_SIGNAL_FENCE;

		break;
	}

	if (status != 0)
		return status;

	/* The memory order, and for a compare-exchange the order on failure. */
	status = parse_order(state, &draft->order);
	if (status != 0)
		return status;

	if (draft->op == IR_CMPXCHG) {
		status = parse_order(state, &draft->failure_order);
		if (status != 0)
			return status;
	}

	/* Succeeded: the atomic is described. */
	return 0;
}

/* Reads a memory order word. */
static int
parse_order(
	struct parse_state *state,
	enum ir_memory_order *order)
{
	const char *start;
	size_t length;
	unsigned index;
	const char *name;

	/* The word, matched against the six order names. */
	skip_blanks(state);
	start = state->text + state->position;
	length = 0;
	while (is_word_char(peek(state))) {
		state->position++;
		length++;
	}

	for (index = 0;
	     index < 6;
	     index++) {
		name = ir_order_name((enum ir_memory_order)index);
		if (strlen(name) == length && memcmp(name, start, length) == 0) {
			*order = (enum ir_memory_order)index;
			return 0;
		}
	}

	/* Nothing matched. */
	parse_error(state, "expected a memory order (relaxed, consume, acquire, release, acq_rel or seq_cst)");
	return -1;
}

/* Reads a signed integer: decimal or hexadecimal, with an optional leading minus. */
static int
parse_int(
	struct parse_state *state,
	int64_t *value)
{
	uint64_t magnitude;
	int negative;
	int status;

	/* A minus sign, then the magnitude. */
	skip_blanks(state);
	negative = 0;
	if (peek(state) == '-') {
		state->position++;
		negative = 1;
	}

	status = parse_uint(state, &magnitude);
	if (status != 0)
		return status;

	/* A negative number can have a magnitude one larger than the largest positive number. */
	if (negative) {
		if (magnitude > ((uint64_t)1 << 63)) {
			parse_error(state, "number out of range");
			return -1;
		}

		*value = (int64_t)(~magnitude + 1);
		return 0;
	}

	/* A positive number is read as 64 bits, so a hexadecimal pattern may have the top bit set. */
	*value = (int64_t)magnitude;

	/* Succeeded: the value is read. */
	return 0;
}

/* Reads an unsigned integer, decimal or hexadecimal (0x), up to 64 bits. */
static int
parse_uint(
	struct parse_state *state,
	uint64_t *value)
{
	uint64_t result;
	unsigned digit;
	int character;
	int count;

	skip_blanks(state);
	result = 0;
	count = 0;

	/* Hexadecimal after 0x; the value must not outgrow 64 bits. */
	if (peek(state) == '0' && (peek_at(state, 1) == 'x' || peek_at(state, 1) == 'X')) {
		state->position += 2;
		for (;;) {
			character = peek(state);
			if (!is_hex_digit(character))
				break;

			if ((result >> 60) != 0) {
				parse_error(state, "number out of range");
				return -1;
			}

			if (character >= 'a')
				digit = (unsigned)(character - 'a' + 10);
			else if (character >= 'A')
				digit = (unsigned)(character - 'A' + 10);
			else
				digit = (unsigned)(character - '0');

			result = (result << 4) | digit;
			state->position++;
			count++;
		}
	} else {
		/* Decimal; the value must not outgrow 64 bits. */
		for (;;) {
			character = peek(state);
			if (!is_digit(character))
				break;

			digit = (unsigned)(character - '0');
			if (result > (UINT64_MAX - digit) / 10) {
				parse_error(state, "number out of range");
				return -1;
			}

			result = result * 10 + digit;
			state->position++;
			count++;
		}
	}

	/* A number has at least one digit and does not run into letters. */
	if (count == 0) {
		parse_error(state, "expected a number");
		return -1;
	}

	if (is_word_char(peek(state))) {
		parse_error(state, "malformed number");
		return -1;
	}

	/* Succeeded: the number is read. */
	*value = result;
	return 0;
}

/* Reads a name after prefix; the name is not copied. */
static int
parse_name(
	struct parse_state *state,
	char prefix,
	const char **name,
	size_t *length)
{
	size_t count;

	/* The prefix, then a name that starts with a letter, underscore or dot. */
	skip_blanks(state);
	if (peek(state) != prefix) {
		error_format(state, "expected a name starting with %c", prefix);
		return -1;
	}

	state->position++;
	if (!is_name_start(peek(state))) {
		parse_error(state, "expected a name");
		return -1;
	}

	*name = state->text + state->position;
	count = 0;
	while (is_name_char(peek(state))) {
		state->position++;
		count++;
	}

	*length = count;

	/* Succeeded: the name is located in the text. */
	return 0;
}

/* Reads an inline assembly statement: the text, the operands in parentheses, then basic, memory and clobber(...). */
static int
parse_asm_inst(
	struct parse_state *state,
	struct ir_inst *draft)
{
	struct ir_asm_operand operands[IR_ASM_MAX_OPERANDS];
	const char *clobbers[IR_ASM_MAX_CLOBBERS];
	const char *text;
	char name[16];
	size_t length;
	struct ir_asm_operand *operand;
	struct ir_asm *inline_asm;
	unsigned operand_count;
	unsigned output_count;
	unsigned clobber_count;
	unsigned flags;
	enum ir_type type;
	int is_output;
	int status;
	int has_inputs;
	int letter;

	/* The template, kept in the module. */
	zc_buf_reset(&state->string);
	status = parse_string(state, &state->string);
	if (status != 0)
		return status;

	text = zc_arena_strndup(&state->module->arena, (const char *)state->string.data, state->string.length);
	flags = 0;
	operand_count = 0;
	output_count = 0;
	clobber_count = 0;
	has_inputs = 0;
	memset(operands, 0, sizeof(operands));
	status = expect_char(state, '(');
	if (status != 0)
		return status;

	/* Each operand: out or in, '&' for an early output, its letter and type, then its value. */
	skip_blanks(state);
	if (peek(state) != ')') {
		for (;;) {
			if (at_word(state, "out")) {
				expect_word(state, "out");
				is_output = 1;
			} else if (at_word(state, "in")) {
				expect_word(state, "in");
				is_output = 0;
			} else {
				parse_error(state, "expected out or in");
				return -1;
			}

			if (operand_count >= IR_ASM_MAX_OPERANDS) {
				parse_error(state, "too many asm operands");
				return -1;
			}

			operand = &operands[operand_count];
			if (is_output != 0) {
				if (has_inputs != 0) {
					parse_error(state, "asm outputs come before inputs");
					return -1;
				}

				operand->flags |= IR_ASM_OPD_OUT;
				output_count++;
				if (peek(state) == '&') {
					state->position++;
					operand->flags |= IR_ASM_OPD_EARLY;
				}
			} else {
				has_inputs = 1;
			}

			skip_blanks(state);
			letter = peek(state);
			if (strchr(IR_ASM_LETTERS, letter) == NULL || letter == '\0') {
				parse_error(state, "expected an asm operand letter");
				return -1;
			}

			state->position++;
			operand->letter = (char)letter;

			/* A register variable names its register after an @. */
			if (peek(state) == '@') {
				state->position++;
				length = 0;
				while ((peek(state) >= 'a' && peek(state) <= 'z') || (peek(state) >= '0' && peek(state) <= '9')) {
					if (length >= sizeof(name) - 1) {
						parse_error(state, "the register name is too long");
						return -1;
					}

					name[length++] = (char)peek(state);
					state->position++;
				}

				if (length == 0) {
					parse_error(state, "expected a register name after @");
					return -1;
				}

				operand->reg = zc_arena_strndup(&state->module->arena, name, length);
			}

			status = expect_char(state, '.');
			if (status != 0)
				return status;

			status = parse_type_word(state, 1, 0, &type);
			if (status != 0)
				return status;

			if (type != IR_VOID && !ir_type_is_int(type) && type != IR_F32 && type != IR_F64) {
				parse_error(state, "expected an asm operand type");
				return -1;
			}

			operand->type = type;

			/* An output and a memory operand are addresses; the others are values. */
			if (is_output != 0 || operand->letter == 'm')
				status = parse_bracketed(state, &operand->value);
			else
				status = parse_operand(state, type, &operand->value);

			if (status != 0)
				return status;

			operand_count++;
			if (!accept_char(state, ','))
				break;
		}
	}

	status = expect_char(state, ')');
	if (status != 0)
		return status;

	/* The marks after the list, in this order, each at most once. */
	if (at_word(state, "basic")) {
		expect_word(state, "basic");
		flags |= IR_ASM_BASIC;
	}

	if (at_word(state, "memory")) {
		expect_word(state, "memory");
		flags |= IR_ASM_MEMORY;
	}

	if (at_word(state, "clobber")) {
		expect_word(state, "clobber");
		status = expect_char(state, '(');
		if (status != 0)
			return status;

		for (;;) {
			if (clobber_count >= IR_ASM_MAX_CLOBBERS) {
				parse_error(state, "too many asm clobbers");
				return -1;
			}

			zc_buf_reset(&state->string);
			status = parse_string(state, &state->string);
			if (status != 0)
				return status;

			clobbers[clobber_count] = zc_arena_strndup(&state->module->arena, (const char *)state->string.data, state->string.length);
			clobber_count++;
			if (!accept_char(state, ','))
				break;
		}

		status = expect_char(state, ')');
		if (status != 0)
			return status;
	}

	/* The description goes into the module. */
	inline_asm = ir_asm_new(state->module, operand_count, clobber_count);
	inline_asm->text = text;
	inline_asm->flags = flags;
	inline_asm->output_count = output_count;
	if (operand_count > 0)
		memcpy(inline_asm->operands, operands, (size_t)operand_count * sizeof(*operands));

	if (clobber_count > 0)
		memcpy(inline_asm->clobbers, clobbers, (size_t)clobber_count * sizeof(*clobbers));

	draft->inline_asm = inline_asm;

	/* Succeeded: the statement is read. */
	return 0;
}

/* Reads a quoted string with escapes into text (the bytes only, no NUL). */
static int
parse_string(
	struct parse_state *state,
	struct zc_buf *text)
{
	int character;
	int high;
	int low;

	/* The opening quote. */
	skip_blanks(state);
	if (peek(state) != '"') {
		parse_error(state, "expected a quoted string");
		return -1;
	}

	state->position++;

	/* The characters up to the closing quote; a backslash starts an escape. */
	for (;;) {
		if (state->position >= state->line_end) {
			parse_error(state, "the string is not closed");
			return -1;
		}

		character = peek(state);
		state->position++;
		if (character == '"')
			break;

		if (character != '\\') {
			zc_buf_putc(text, character);
			continue;
		}

		character = peek(state);
		state->position++;
		if (character == '\\' || character == '"') {
			zc_buf_putc(text, character);
		} else if (character == 'n') {
			zc_buf_putc(text, '\n');
		} else if (character == 't') {
			zc_buf_putc(text, '\t');
		} else if (character == 'x') {
			high = peek(state);
			low = peek_at(state, 1);
			if (!is_hex_digit(high) || !is_hex_digit(low)) {
				parse_error(state, "expected two hexadecimal digits after \\x");
				return -1;
			}

			state->position += 2;
			if (high >= 'a')
				high = high - 'a' + 10;
			else if (high >= 'A')
				high = high - 'A' + 10;
			else
				high = high - '0';

			if (low >= 'a')
				low = low - 'a' + 10;
			else if (low >= 'A')
				low = low - 'A' + 10;
			else
				low = low - '0';

			zc_buf_putc(text, high * 16 + low);
		} else {
			parse_error(state, "unknown escape in the string");
			return -1;
		}
	}

	/* Succeeded: the string is decoded. */
	return 0;
}

/* Reads the word and fails if it is not there. */
static int
expect_word(
	struct parse_state *state,
	const char *word)
{
	/* Takes the word if it is next. */
	if (at_word(state, word)) {
		state->position += strlen(word);
		return 0;
	}

	error_format(state, "expected '%s'", word);
	return -1;
}

/* Tells whether the word is next, as a whole word. */
static int
at_word(
	struct parse_state *state,
	const char *word)
{
	size_t length;

	/* The bytes must match and the next byte must not continue the word. */
	skip_blanks(state);
	length = strlen(word);
	if (state->position + length > state->line_end)
		return 0;

	if (memcmp(state->text + state->position, word, length) != 0)
		return 0;

	if (state->position + length < state->line_end && is_word_char((unsigned char)state->text[state->position + length]))
		return 0;

	/* Succeeded: the word is next. */
	return 1;
}

/* Skips blanks and a comment to the end of the line. */
static void
skip_blanks(
	struct parse_state *state)
{
	int character;

	/* Spaces, tabs and carriage returns are blanks; a semicolon starts a comment to the end of the line. */
	for (;;) {
		character = peek(state);
		if (character == ' ' || character == '\t' || character == '\r') {
			state->position++;
			continue;
		}

		if (character == ';')
			state->position = state->line_end;

		break;
	}
}

/* Maps a text register number to the function's register, creating it if needed. */
static ir_vreg
vreg_map(
	struct parse_state *state,
	unsigned long number,
	enum ir_type type,
	int is_definition)
{
	struct ir_func *func;
	unsigned char *entry;
	enum ir_type *stored;

	func = state->func;

	/* Register 0 is the placeholder, and a number far above the registers so far is refused. */
	if (number == 0) {
		parse_error(state, "register v0 does not exist");
		return 0;
	}

	if (number > (unsigned long)func->vreg_count + PARSE_MAX_GAP) {
		parse_error(state, "register number is too large");
		return 0;
	}

	/* Makes the registers up to this one; a register not yet seen has a placeholder type. */
	while (func->vreg_count < number) {
		ir_vreg_new(func, IR_I32);
		entry = zc_vec_push(&state->vreg_state);
		*entry = PARSE_VREG_UNTYPED;
	}

	/* The first mention fixes the register's type; later ones must agree. */
	entry = zc_vec_at(&state->vreg_state, number);
	stored = zc_vec_at(&func->vreg_types, number);
	if (*entry == PARSE_VREG_UNTYPED) {
		*stored = type;
		*entry = PARSE_VREG_USED;
	} else if (*stored != type) {
		error_format(state, "register v%lu is %s here but was %s before", number, ir_type_name(type), ir_type_name(*stored));
		return 0;
	}

	if (is_definition)
		*entry = PARSE_VREG_DEFINED;

	/* Succeeded: the register's number is the text's number. */
	return (ir_vreg)number;
}

/* Maps a text block number to the function's block, creating it if needed. */
static struct ir_block *
block_map(
	struct parse_state *state,
	unsigned long number)
{
	struct ir_func *func;

	func = state->func;

	/* A block number far above the blocks so far is refused. */
	if (number > (unsigned long)ir_block_count(func) + PARSE_MAX_GAP) {
		parse_error(state, "block number is too large");
		return NULL;
	}

	/* Makes the blocks up to this one; the text numbers them by position. */
	while ((unsigned long)ir_block_count(func) <= number)
		ir_block_new(func);

	/* Succeeded: the block of that number. */
	return ir_block_at(func, (uint32_t)number);
}

/* Checks that every mapped block was defined, and ends the function. */
static int
finish_func(
	struct parse_state *state)
{
	unsigned char *entry;
	size_t position;
	const struct ir_omp_region *region;

	/* A branch to a block whose label never came leaves a block without a definition. */
	if (state->func == NULL) {
		parse_error(state, "} outside a function");
		return -1;
	}

	if ((unsigned long)ir_block_count(state->func) != state->label_count) {
		error_format(state, "block b%lu is used but has no label", (unsigned long)state->label_count);
		return -1;
	}

	/* A slot made room for between parameters needs its own line. */
	for (position = 0;
	     position < state->slot_state.count;
	     position++) {
		entry = zc_vec_at(&state->slot_state, position);
		if (*entry == PARSE_SLOT_PENDING) {
			error_format(state, "slot s%lu has no line", (unsigned long)position);
			return -1;
		}
	}

	/* A region's register range may end above the registers any instruction names; the registers in between are made. */
	for (position = 0;
	     position < state->func->omp_regions.count;
	     position++) {
		region = zc_vec_at(&state->func->omp_regions, position);
		if (region->vreg_end == IR_NONE || (unsigned long)region->vreg_end <= (unsigned long)state->func->vreg_count + 1UL)
			continue;

		if ((unsigned long)region->vreg_end - 1UL - (unsigned long)state->func->vreg_count > PARSE_MAX_GAP) {
			parse_error(state, "register number is too large");
			return -1;
		}

		while ((unsigned long)state->func->vreg_count + 1UL < (unsigned long)region->vreg_end) {
			ir_vreg_new(state->func, IR_I32);
			entry = zc_vec_push(&state->vreg_state);
			*entry = PARSE_VREG_UNTYPED;
		}
	}

	/* The function is complete. */
	state->in_func = 0;
	state->func = NULL;
	state->builder.block = NULL;

	/* Succeeded: the function body is accepted. */
	return 0;
}

/* Writes one diagnostic at the reader's position and stops the reading. */
static void
parse_error(
	struct parse_state *state,
	const char *what)
{
	struct zc_loc loc;

	/* Only the first error of a text is written; the rest would follow from it. */
	if (state->failed)
		return;

	loc.file = state->name;
	loc.line = state->line;
	loc.column = (unsigned long)(state->position - state->line_start) + 1;
	zc_error(state->module->diag, &loc, "%s", what);
	state->failed = 1;
}

/* Formats a message and writes it as the reader's diagnostic. */
static void
error_format(
	struct parse_state *state,
	const char *format,
	...)
{
	char text[256];
	va_list arguments;

	/* Formats into a fixed buffer; a name too long to fit is cut short. */
	va_start(arguments, format);
	vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);

	parse_error(state, text);
}

/* Returns the next byte of the line, or 0 at its end. */
static int
peek(
	struct parse_state *state)
{
	/* Bytes are read as unsigned so that none is taken for the end of the line. */
	if (state->position >= state->line_end)
		return 0;

	return (unsigned char)state->text[state->position];
}

/* Returns the byte distance bytes after the next one, or 0 past the end of the line. */
static int
peek_at(
	struct parse_state *state,
	size_t distance)
{
	/* Bytes are read as unsigned so that none is taken for the end of the line. */
	if (state->position + distance >= state->line_end)
		return 0;

	return (unsigned char)state->text[state->position + distance];
}

/* Tells whether the rest of the line is blank or a comment. */
static int
at_end(
	struct parse_state *state)
{
	/* Blanks and a comment are skipped first. */
	skip_blanks(state);
	if (state->position >= state->line_end)
		return 1;

	return 0;
}

/* Fails unless the rest of the line is blank or a comment. */
static int
expect_end(
	struct parse_state *state)
{
	if (!at_end(state)) {
		parse_error(state, "unexpected text at the end of the line");
		return -1;
	}

	return 0;
}

/* Takes the character if it is next; returns 1 if it was. */
static int
accept_char(
	struct parse_state *state,
	char wanted)
{
	skip_blanks(state);
	if (peek(state) == wanted) {
		state->position++;
		return 1;
	}

	return 0;
}

/* Takes the character, or fails. */
static int
expect_char(
	struct parse_state *state,
	char wanted)
{
	if (accept_char(state, wanted))
		return 0;

	error_format(state, "expected '%c'", wanted);
	return -1;
}

/* Tells whether the character is a decimal digit. */
static int
is_digit(
	int character)
{
	if (character >= '0' && character <= '9')
		return 1;

	return 0;
}

/* Tells whether the character is a hexadecimal digit. */
static int
is_hex_digit(
	int character)
{
	if (is_digit(character))
		return 1;

	if (character >= 'a' && character <= 'f')
		return 1;

	if (character >= 'A' && character <= 'F')
		return 1;

	return 0;
}

/* Tells whether the character can be inside a word: a letter, digit or underscore. */
static int
is_word_char(
	int character)
{
	if (is_digit(character))
		return 1;

	if (character >= 'a' && character <= 'z')
		return 1;

	if (character >= 'A' && character <= 'Z')
		return 1;

	if (character == '_')
		return 1;

	return 0;
}

/* Tells whether the character can start a symbol name. */
static int
is_name_start(
	int character)
{
	if (is_digit(character))
		return 0;

	if (is_word_char(character))
		return 1;

	if (character == '.')
		return 1;

	return 0;
}

/* Tells whether the character can continue a symbol name. */
static int
is_name_char(
	int character)
{
	if (is_word_char(character))
		return 1;

	if (character == '.' || character == '$')
		return 1;

	return 0;
}

/* Reads one operand; a symbol takes a +/- offset only when allow_offset is set. */
static int
parse_operand_ex(
	struct parse_state *state,
	enum ir_type type,
	int allow_offset,
	struct ir_operand *operand)
{
	int character;
	unsigned long number;
	const char *name;
	size_t name_length;
	uint32_t symbol;
	int64_t offset;
	int64_t value;
	ir_vreg vreg;
	int status;

	memset(operand, 0, sizeof(*operand));
	skip_blanks(state);
	character = peek(state);

	/* A register: v and a number. */
	if (character == 'v' && is_digit(peek_at(state, 1))) {
		state->position++;
		status = parse_decimal_number(state, &number);
		if (status != 0)
			return status;

		vreg = vreg_map(state, number, type, 0);
		if (vreg == 0)
			return -1;

		*operand = ir_opd_vreg(vreg);
		return 0;
	}

	/* A block: b and a number. */
	if (character == 'b' && is_digit(peek_at(state, 1))) {
		state->position++;
		status = parse_decimal_number(state, &number);
		if (status != 0)
			return status;

		if (block_map(state, number) == NULL)
			return -1;

		*operand = ir_opd_block((uint32_t)number);
		return 0;
	}

	/* The address of a symbol, with an optional offset. */
	if (character == '$') {
		status = parse_name(state, '$', &name, &name_length);
		if (status != 0)
			return status;

		status = lookup_symbol(state, name, name_length, &symbol);
		if (status != 0)
			return status;

		offset = 0;
		if (allow_offset && (peek(state) == '+' || peek(state) == '-')) {
			status = parse_term(state, &offset);
			if (status != 0)
				return status;
		}

		*operand = ir_opd_global(symbol, offset);
		return 0;
	}

	/* An integer immediate. */
	if (is_digit(character) || character == '-') {
		status = parse_int(state, &value);
		if (status != 0)
			return status;

		*operand = ir_opd_imm((uint64_t)value);
		return 0;
	}

	/* Nothing that starts an operand. */
	parse_error(state, "expected an operand");
	return -1;
}

/* Reads an operand inside brackets that carry no offset of their own. */
static int
parse_bracketed(
	struct parse_state *state,
	struct ir_operand *operand)
{
	int status;

	/* The bracket, an address-valued operand, the closing bracket. */
	status = expect_char(state, '[');
	if (status != 0)
		return status;

	status = parse_operand(state, ir_pointer_type(state->module), operand);
	if (status != 0)
		return status;

	status = expect_char(state, ']');
	if (status != 0)
		return status;

	/* Succeeded: the address operand is read. */
	return 0;
}

/* Reads a sign and a magnitude as one signed term: +4, -16. */
static int
parse_term(
	struct parse_state *state,
	int64_t *value)
{
	uint64_t magnitude;
	int negative;
	int status;

	/* The sign is required and directly followed by the number. */
	negative = 0;
	if (peek(state) == '-')
		negative = 1;
	else if (peek(state) != '+') {
		parse_error(state, "expected + or -");
		return -1;
	}

	state->position++;
	status = parse_uint(state, &magnitude);
	if (status != 0)
		return status;

	/* The most negative number has a magnitude one above the largest positive one. */
	if (negative) {
		if (magnitude > ((uint64_t)1 << 63)) {
			parse_error(state, "offset out of range");
			return -1;
		}

		*value = (int64_t)(~magnitude + 1);
		return 0;
	}

	if (magnitude > (uint64_t)INT64_MAX) {
		parse_error(state, "offset out of range");
		return -1;
	}

	*value = (int64_t)magnitude;

	/* Succeeded: the term is read. */
	return 0;
}

/* Reads decimal digits that make a number below 2^32. */
static int
parse_decimal_number(
	struct parse_state *state,
	unsigned long *value)
{
	unsigned long result;
	int count;

	/* The digits; a longer number than a register or block can have is refused. */
	result = 0;
	count = 0;
	while (is_digit(peek(state))) {
		if (result > 0x0FFFFFFFUL) {
			parse_error(state, "number out of range");
			return -1;
		}

		result = result * 10 + (unsigned long)(peek(state) - '0');
		state->position++;
		count++;
	}

	if (count == 0) {
		parse_error(state, "expected a number");
		return -1;
	}

	if (is_word_char(peek(state))) {
		parse_error(state, "malformed number");
		return -1;
	}

	/* Succeeded: the number is read. */
	*value = result;
	return 0;
}

/* Reads a type word (i8 ... f128, and void or blk when allowed). */
static int
parse_type_word(
	struct parse_state *state,
	int allow_void,
	int allow_blk,
	enum ir_type *type)
{
	const char *start;
	size_t length;

	/* The word, matched against the type names. */
	skip_blanks(state);
	start = state->text + state->position;
	length = 0;
	while (is_word_char(peek(state))) {
		state->position++;
		length++;
	}

	if (!match_type(start, length, allow_void, allow_blk, type)) {
		parse_error(state, "expected a type");
		return -1;
	}

	/* Succeeded: the type is read. */
	return 0;
}

/* Reads an aggregate layout name A<n> and finds the layout. */
static int
parse_agg_ref(
	struct parse_state *state,
	const struct ir_agg **agg)
{
	unsigned long number;
	int status;

	/* The letter A and the number. */
	skip_blanks(state);
	if (peek(state) != 'A') {
		parse_error(state, "expected a layout name such as A0");
		return -1;
	}

	state->position++;
	status = parse_decimal_number(state, &number);
	if (status != 0)
		return status;

	if (number >= state->aggs.count) {
		error_format(state, "layout A%lu is not defined", number);
		return -1;
	}

	*agg = *(const struct ir_agg **)zc_vec_at(&state->aggs, number);

	/* Succeeded: the layout is found. */
	return 0;
}

/* Refuses the inline, returnstwice, msabi and regparm words on a symbol that has no function body. */
static int
reject_inline_words(
	struct parse_state *state)
{
	if (state->inline_mode_word == IR_INLINE_HINT) {
		parse_error(state, "inlinehint belongs to a function with a body");
		return -1;
	}

	if (state->inline_mode_word == IR_INLINE_NEVER) {
		parse_error(state, "noinline belongs to a function with a body");
		return -1;
	}

	if (state->inline_mode_word == IR_INLINE_ALWAYS) {
		parse_error(state, "alwaysinline belongs to a function with a body");
		return -1;
	}

	if (state->returns_twice) {
		parse_error(state, "returnstwice belongs to a function with a body");
		return -1;
	}

	if (state->msabi) {
		parse_error(state, "msabi belongs to a function with a body");
		return -1;
	}

	if (state->regparm != 0) {
		parse_error(state, "regparm belongs to a function with a body");
		return -1;
	}

	return 0;
}

/* Reads the attribute words after a symbol's name or linkage. */
static int
parse_attrs(
	struct parse_state *state,
	struct ir_symbol *symbol)
{
	int status;
	char *copy;
	uint64_t align;

	/* Takes attribute words for as long as one is next. */
	for (;;) {
		if (at_word(state, "weak")) {
			expect_word(state, "weak");
			symbol->weak = 1;
		} else if (at_word(state, "hidden")) {
			expect_word(state, "hidden");
			symbol->visibility = 2;
		} else if (at_word(state, "protected")) {
			expect_word(state, "protected");
			symbol->visibility = 3;
		} else if (at_word(state, "internal")) {
			expect_word(state, "internal");
			symbol->visibility = 1;
		} else if (at_word(state, "readonly")) {
			expect_word(state, "readonly");
			symbol->read_only = 1;
		} else if (at_word(state, "string")) {
			expect_word(state, "string");
			symbol->string_literal = 1;
		} else if (at_word(state, "keep")) {
			expect_word(state, "keep");
			symbol->keep = 1;
		} else if (at_word(state, "tls")) {
			expect_word(state, "tls");
			symbol->thread_local = 1;
		} else if (at_word(state, "saves_all")) {
			expect_word(state, "saves_all");
			state->saves_all = 1;
		} else if (at_word(state, "inlinehint")) {
			expect_word(state, "inlinehint");
			state->inline_mode_word = IR_INLINE_HINT;
		} else if (at_word(state, "noinline")) {
			expect_word(state, "noinline");
			state->inline_mode_word = IR_INLINE_NEVER;
		} else if (at_word(state, "alwaysinline")) {
			expect_word(state, "alwaysinline");
			state->inline_mode_word = IR_INLINE_ALWAYS;
		} else if (at_word(state, "returnstwice")) {
			expect_word(state, "returnstwice");
			state->returns_twice = 1;
		} else if (at_word(state, "msabi")) {
			expect_word(state, "msabi");
			state->msabi = 1;
		} else if (at_word(state, "regparm1")) {
			expect_word(state, "regparm1");
			state->regparm = 1;
		} else if (at_word(state, "regparm2")) {
			expect_word(state, "regparm2");
			state->regparm = 2;
		} else if (at_word(state, "regparm3")) {
			expect_word(state, "regparm3");
			state->regparm = 3;
		} else if (at_word(state, "discardable")) {
			expect_word(state, "discardable");
			symbol->discardable = 1;
		} else if (at_word(state, "section")) {
			expect_word(state, "section");
			zc_buf_reset(&state->string);
			status = parse_string(state, &state->string);
			if (status != 0)
				return status;

			copy = zc_arena_strndup(&state->module->arena, (const char *)state->string.data, state->string.length);
			symbol->section = copy;
		} else if (at_word(state, "alias")) {
			expect_word(state, "alias");
			zc_buf_reset(&state->string);
			status = parse_string(state, &state->string);
			if (status != 0)
				return status;

			copy = zc_arena_strndup(&state->module->arena, (const char *)state->string.data, state->string.length);
			symbol->alias = copy;
		} else if (at_word(state, "align")) {
			/* The alignment an attribute asks of a function. */
			expect_word(state, "align");
			status = parse_uint(state, &align);
			if (status != 0)
				return status;

			symbol->align = (unsigned)align;
		} else {
			break;
		}
	}

	/* Succeeded: the attributes are applied. */
	return 0;
}

/* Reads the linkage word, global or local. */
static int
parse_linkage(
	struct parse_state *state,
	struct ir_symbol *symbol)
{
	/* Global is external, local is internal. */
	if (at_word(state, "global")) {
		expect_word(state, "global");
		symbol->linkage = IR_LINK_EXTERNAL;
		return 0;
	}

	if (at_word(state, "local")) {
		expect_word(state, "local");
		symbol->linkage = IR_LINK_INTERNAL;
		return 0;
	}

	parse_error(state, "expected global or local");
	return -1;
}

/* Reads the marks after an instruction's operands: !volatile and @"file":line:column. */
static int
parse_trailers(
	struct parse_state *state,
	struct ir_inst *draft)
{
	uint64_t line;
	uint64_t column;
	char *copy;
	int status;

	/* A volatile mark belongs to loads and stores only. */
	skip_blanks(state);
	if (peek(state) == '!') {
		state->position++;
		status = expect_word(state, "volatile");
		if (status != 0)
			return status;

		if (draft->op != IR_LOAD && draft->op != IR_STORE && draft->op != IR_ASM) {
			parse_error(state, "only a load, a store or an asm can be volatile");
			return -1;
		}

		draft->flags |= IR_FLAG_VOLATILE;
	}

	/* The source position: a quoted file name, a line and a column. */
	skip_blanks(state);
	if (peek(state) == '@') {
		state->position++;
		zc_buf_reset(&state->string);
		status = parse_string(state, &state->string);
		if (status == 0)
			status = expect_char(state, ':');

		if (status == 0)
			status = parse_uint(state, &line);

		if (status == 0)
			status = expect_char(state, ':');

		if (status == 0)
			status = parse_uint(state, &column);

		if (status != 0)
			return status;

		if (line > 0xFFFFFFFFUL || column > 0xFFFFFFFFUL) {
			parse_error(state, "source position out of range");
			return -1;
		}

		/* The file name is shared with the last position that had the same one. */
		if (state->string.length > 0) {
			if (state->last_file != NULL && strlen(state->last_file) == state->string.length && memcmp(state->last_file, state->string.data, state->string.length) == 0) {
				draft->loc.file = state->last_file;
			} else {
				copy = zc_arena_strndup(&state->module->arena, (const char *)state->string.data, state->string.length);
				state->last_file = copy;
				draft->loc.file = copy;
			}
		}

		draft->loc.line = (unsigned long)line;
		draft->loc.column = (unsigned long)column;
	}

	/* Succeeded: the marks are applied. */
	return 0;
}

/* Reads the value of a const: an integer, or the bits of a floating object. */
static int
parse_const_value(
	struct parse_state *state,
	struct ir_inst *draft)
{
	int64_t value;
	uint64_t high;
	uint64_t low;
	int status;

	/* Integers read as signed numbers (a pattern with the top bit set is allowed). */
	if (ir_type_is_int(draft->type)) {
		status = parse_int(state, &value);
		if (status != 0)
			return status;

		/* The value is held in its type's bits with the upper bits zero, as the front end holds it (a negative number is its two's complement). */
		draft->imm_low = zc_int_wrap((uint64_t)value, ir_type_size(draft->type) * 8, 0);
		return 0;
	}

	/* F32 and F64 give the object's bits as one number. */
	if (draft->type == IR_F32 || draft->type == IR_F64) {
		status = parse_uint(state, &low);
		if (status != 0)
			return status;

		if (draft->type == IR_F32 && !fits_unsigned(low, 32)) {
			parse_error(state, "an f32 constant has 32 bits");
			return -1;
		}

		draft->imm_low = low;
		return 0;
	}

	/* F80 and F128 give the high and low parts as high:low. */
	status = parse_uint(state, &high);
	if (status == 0)
		status = expect_char(state, ':');

	if (status == 0)
		status = parse_uint(state, &low);

	if (status != 0)
		return status;

	if (draft->type == IR_F80 && !fits_unsigned(high, 16)) {
		parse_error(state, "the high part of an f80 constant has 16 bits");
		return -1;
	}

	draft->imm_high = high;
	draft->imm_low = low;

	/* Succeeded: the constant's bits are read. */
	return 0;
}

/* Reads "align" and a number. */
static int
parse_align(
	struct parse_state *state,
	unsigned *align)
{
	uint64_t value;
	int status;

	/* The word and the alignment, which fits an unsigned. */
	status = expect_word(state, "align");
	if (status != 0)
		return status;

	status = parse_uint(state, &value);
	if (status != 0)
		return status;

	if (value > 0xFFFFFFFFUL) {
		parse_error(state, "alignment out of range");
		return -1;
	}

	*align = (unsigned)value;

	/* Succeeded: the alignment is read. */
	return 0;
}

/* Reads a symbol name and finds or creates its symbol (the first pass creates). */
static int
parse_symbol_ref(
	struct parse_state *state,
	int must_exist,
	enum ir_symbol_kind kind,
	uint32_t *index)
{
	const char *name;
	size_t length;
	struct ir_symbol *symbol;
	int status;

	/* The name after the dollar sign. */
	status = parse_name(state, '$', &name, &length);
	if (status != 0)
		return status;

	/* Looks the name up in a NUL-terminated copy. */
	zc_buf_reset(&state->scratch);
	zc_buf_append(&state->scratch, name, length);
	zc_buf_putc(&state->scratch, 0);
	*index = ir_symbol_find(state->module, (const char *)state->scratch.data);

	/* A name found must be of the same kind; the construction function would stop the program otherwise. */
	if (*index != IR_NONE) {
		symbol = ir_symbol_at(state->module, *index);
		if (symbol->kind != kind) {
			error_format(state, "$%s is used as both a function and an object", symbol->name);
			return -1;
		}

		return 0;
	}

	/* A name not found is made in the first pass, and is an error in the second. */
	if (must_exist || state->pass != 0) {
		parse_error(state, "the symbol was not created by the first pass");
		return -1;
	}

	*index = ir_symbol_get(state->module, (const char *)state->scratch.data, kind);

	/* Succeeded: the symbol exists. */
	return 0;
}

/* Finds the symbol of a name in the text; an unknown name is an error. */
static int
lookup_symbol(
	struct parse_state *state,
	const char *name,
	size_t length,
	uint32_t *index)
{
	/* Looks the name up in a NUL-terminated copy. */
	zc_buf_reset(&state->scratch);
	zc_buf_append(&state->scratch, name, length);
	zc_buf_putc(&state->scratch, 0);
	*index = ir_symbol_find(state->module, (const char *)state->scratch.data);
	if (*index == IR_NONE) {
		error_format(state, "undefined symbol $%s", (const char *)state->scratch.data);
		return -1;
	}

	/* Succeeded: the symbol is found. */
	return 0;
}

/* Matches a word against the type names. */
static int
match_type(
	const char *text,
	size_t length,
	int allow_void,
	int allow_blk,
	enum ir_type *type)
{
	unsigned index;
	const char *name;

	/* Compares with each type's name. */
	for (index = (unsigned)IR_VOID;
	     index <= (unsigned)IR_BLK;
	     index++) {
		name = ir_type_name((enum ir_type)index);
		if (strlen(name) != length || memcmp(name, text, length) != 0)
			continue;

		if (index == (unsigned)IR_VOID && !allow_void)
			return 0;

		if (index == (unsigned)IR_BLK && !allow_blk)
			return 0;

		*type = (enum ir_type)index;
		return 1;
	}

	/* No type has that name. */
	return 0;
}

/* Takes the next dot-separated word from rest; returns 0 when there is none. */
static int
next_segment(
	const char **rest,
	size_t *rest_length,
	const char **segment,
	size_t *segment_length)
{
	size_t length;

	/* Nothing left. */
	if (*rest_length == 0)
		return 0;

	/* Skips the dot and takes the word up to the next dot. */
	(*rest)++;
	(*rest_length)--;
	length = 0;
	while (length < *rest_length && (*rest)[length] != '.')
		length++;

	*segment = *rest;
	*segment_length = length;
	*rest += length;
	*rest_length -= length;

	/* Succeeded: a word is taken (it may be empty, which matches nothing). */
	return 1;
}

/* Returns the type of the register an operation writes, or VOID when it writes none. */
static enum ir_type
result_type_of(
	enum ir_op op,
	enum ir_type type,
	enum ir_type pointer)
{
	/* By the operation's class. */
	switch (op) {
	case IR_SLOTADDR:
	case IR_GLOBALADDR:
	case IR_ALLOCA:
	case IR_STACKSAVE:
	case IR_FRAMEADDR:
	case IR_RETADDR:
		return pointer;

	case IR_ICMP:
	case IR_FCMP:
	case IR_CMPXCHG:
		return IR_I32;

	case IR_CALL:
	case IR_VAARG:
		if (type == IR_VOID || type == IR_BLK)
			return IR_VOID;

		return type;

	case IR_COPY:
	case IR_CONST:
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_NEG:
	case IR_NOT:
	case IR_MULHU:
	case IR_MULHS:
	case IR_ROTL:
	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
	case IR_LOAD:
	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_RMW:
		return type;

	default:
		break;
	}

	/* The rest write no register. */
	return IR_VOID;
}

/* Returns the type field of an instruction: the suffix type, or the operation's fixed one. */
static enum ir_type
fixed_type_of(
	enum ir_op op,
	enum ir_type type,
	enum ir_type pointer)
{
	/* Address-producing operations have the pointer type; operations with no type have VOID. */
	switch (op) {
	case IR_SLOTADDR:
	case IR_GLOBALADDR:
	case IR_ALLOCA:
	case IR_STACKSAVE:
	case IR_FRAMEADDR:
	case IR_RETADDR:
		return pointer;

	case IR_MEMCPY:
	case IR_MEMSET:
	case IR_STACKRESTORE:
	case IR_FENCE:
	case IR_VASTART:
	case IR_VACOPY:
	case IR_VAEND:
	case IR_ASM:
	case IR_BR:
	case IR_CBR:
	case IR_RET:
	case IR_UNREACHABLE:
		return IR_VOID;

	default:
		break;
	}

	/* The others carry the type the opcode gave. */
	return type;
}

/* Tells whether value fits in bits bits as an unsigned number. */
static int
fits_unsigned(
	uint64_t value,
	unsigned bits)
{
	/* 64 bits hold everything. */
	if (bits >= 64)
		return 1;

	/* A narrower width holds a value with no bit set above it. */
	if ((value >> bits) != 0)
		return 0;

	return 1;
}
