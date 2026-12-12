/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The front end's test helpers: translation units opened from strings with
 * the tree's libc headers as system headers and diagnostics collected in a
 * memory stream.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * The directory of the tree's libc headers, found once from the path of this source file.
 *
 * It lives to the end of the test program: the preprocessor options of every
 * unit point to it.
 */
static char *libc_directory;

/*
 * The directory of the tree's other headers, found once like libc_directory.
 */
static char *include_directory;

static const char *tree_directory(char **cache, const char *relative);
static int unit_open(struct fe_test_unit *unit, const char *target, const char *source, int with_headers);
static void read_diagnostics(struct fe_test_unit *unit, struct zc_buf *out);

/*
 * Opens source with the preprocessor and a lexer only (unit->ctx.lexer): 0, or -1.
 *
 * The unit's options are the defaults of C89 (E1 extensions accepted, _Bool
 * accepted, no -Wall).  A test that changes them calls fe_lexer_init on
 * unit->ctx.lexer again before reading any token.
 */
int
fe_test_lexer_open(
	struct fe_test_unit *unit,
	const char *target,
	const char *source)
{
	int status;

	/* Opens the source; headers are not searched. */
	status = unit_open(unit, target, source, 0);
	if (status != 0)
		return -1;

	/* Sets the default options of C89. */
	unit->options.standard = FE_STD_C89;
	unit->options.allow_bool = 1;

	/* Starts the token source over the preprocessor. */
	unit->ctx.options = &unit->options;
	unit->ctx.diag = &unit->diag;
	unit->ctx.target = unit->target;
	unit->ctx.pp = unit->pp;
	zc_arena_init(&unit->ctx.arena, 4096);
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the lexer is ready to read tokens. */
	return 0;
}

/*
 * Opens source with the preprocessor and an initialized context, with fe_test flags: 0, or -1.
 *
 * The tree's libc headers and its other headers are searched as system
 * headers; the host's headers are not.
 */
int
fe_test_open(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	unsigned flags)
{
	int status;

	/* Opens the source with the tree's headers. */
	status = unit_open(unit, target, source, 1);
	if (status != 0)
		return -1;

	/* The options the flags ask for, over the defaults of C89. */
	fe_options_init(&unit->options);
	if ((flags & FE_TEST_SYNTAX_ONLY) != 0)
		unit->options.syntax_only = 1;

	if ((flags & FE_TEST_NO_CODEGEN) != 0)
		unit->options.no_codegen = 1;

	if ((flags & FE_TEST_PEDANTIC) != 0)
		unit->options.pedantic = 1;

	if ((flags & FE_TEST_NO_BOOL) != 0)
		unit->options.allow_bool = 0;

	if ((flags & FE_TEST_WALL) != 0)
		unit->options.warn_all = 1;

	/* The module the types and the IR layouts are made in, then the context over it. */
	ir_module_init(&unit->module, unit->target, &unit->diag);
	status = fe_ctx_init(&unit->ctx, &unit->options, unit->pp, &unit->module, &unit->diag);
	if (status != 0) {
		fe_test_close(unit);
		return -1;
	}

	/* Succeeded: the context is ready. */
	return 0;
}

/*
 * Parses the whole translation unit: 0, or -1 when errors were reported.
 */
int
fe_test_parse(
	struct fe_test_unit *unit)
{
	int status;

	/* Reads every external declaration of the unit. */
	status = fe_parse_translation_unit(&unit->ctx);
	if (status != 0)
		return -1;

	/* Succeeded: the unit was read without an error. */
	return 0;
}

/*
 * Returns the body of the file-scope function name after fe_test_parse, or NULL.
 */
const struct fe_stmt *
fe_test_function_body(
	struct fe_test_unit *unit,
	const char *name)
{
	struct fe_symbol *symbol;

	/* Finds the declaration of the function that is visible by that name. */
	symbol = fe_scope_lookup(&unit->ctx, name);
	if (symbol == NULL)
		return NULL;

	/* A declaration that was not defined has no body. */
	if (symbol->function == NULL)
		return NULL;

	/* Succeeded: the body the parser kept with the function. */
	return symbol->function->body;
}

/*
 * Translates the unit into unit->module: 0, or -1.
 */
int
fe_test_compile(
	struct fe_test_unit *unit)
{
	ZC_UNUSED_PARAMETER(unit);

	ZC_STUB();
	return -1;
}

/*
 * Compiles source, verifies the IR and runs main in the interpreter.
 *
 * Until the whole translation exists, the unit is parsed and the IR of every
 * function with a body is generated here, in the order the file declared them.
 */
int
fe_test_run(
	const char *target,
	const char *source,
	int *exit_status,
	struct zc_buf *output)
{
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	struct fe_symbol **symbols;
	struct fe_symbol *symbol;
	size_t index;
	int status;
	int outcome;

	/* Opens the source with the checks and the code generation on. */
	status = fe_test_open(&unit, target, source, 0);
	if (status != 0)
		return -1;

	/* Reads the unit; a program that does not compile cannot run. */
	status = fe_test_parse(&unit);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	/* Generates the IR of every function that has a body. */
	symbols = (struct fe_symbol **)unit.ctx.file_symbols.items;
	for (index = 0;
	     index < unit.ctx.file_symbols.count;
	     index++) {
		symbol = symbols[index];
		if (symbol->kind != FE_SYM_FUNCTION || symbol->function == NULL)
			continue;

		status = fe_irgen_function(&unit.ctx, symbol, symbol->function);
		if (status != 0) {
			fe_test_close(&unit);
			return -1;
		}
	}

	/* The IR must satisfy the rules of the IR before it runs. */
	status = ir_verify(&unit.module, &unit.diag);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	/* Runs main; only a normal exit counts. */
	ir_interp_options_init(&options);
	status = ir_interp_run(&unit.module, &options, &result);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	outcome = -1;
	if (result.status == IR_INTERP_EXIT) {
		*exit_status = result.exit_code & 255;
		if (output != NULL && result.output.length != 0)
			zc_buf_append(output, result.output.data, result.output.length);

		outcome = 0;
	}

	ir_interp_result_free(&result);
	fe_test_close(&unit);

	/* Succeeded when main exited: the status and the output are returned. */
	return outcome;
}

/*
 * Returns the printed type of the visible symbol name (a static buffer).
 */
const char *
fe_test_type_of(
	struct fe_test_unit *unit,
	const char *name)
{
	static char text[1024];
	struct fe_symbol *symbol;
	struct zc_buf buffer;
	size_t length;

	/* Finds the declaration that is visible by that name. */
	symbol = fe_scope_lookup(&unit->ctx, name);
	if (symbol == NULL)
		return NULL;

	if (symbol->type == NULL)
		return NULL;

	/* Prints the type, then copies the text into the buffer that outlives the call. */
	zc_buf_init(&buffer);
	fe_type_print(symbol->type, &buffer);
	length = buffer.length;
	if (length >= sizeof(text))
		length = sizeof(text) - 1;

	memcpy(text, buffer.data, length);
	text[length] = '\0';
	zc_buf_free(&buffer);

	/* Succeeded: the printed type. */
	return text;
}

/*
 * Types "(expression);" inside a function after declarations and writes the printed type of its root and the diagnostics: 0, or -1.
 */
int
fe_test_expr_type(
	const char *target,
	const char *declarations,
	const char *expression,
	struct zc_buf *type_text,
	struct zc_buf *diagnostics)
{
	struct fe_test_unit unit;
	struct zc_buf source;
	const struct fe_stmt *body;
	const struct fe_stmt *last;
	int status;

	/* Makes the text of a function whose body is the declarations and then the expression as a statement. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "void fe_test_expression(void)\n{\n");
	zc_buf_puts(&source, declarations);
	zc_buf_puts(&source, "\n(");
	zc_buf_puts(&source, expression);
	zc_buf_puts(&source, ");\n}\n");
	zc_buf_putc(&source, 0);

	/* Opens it with the checks of the expressions on and no code generation. */
	status = fe_test_open(&unit, target, (const char *)source.data, FE_TEST_NO_CODEGEN);
	zc_buf_free(&source);
	if (status != 0)
		return -1;

	/* Reads the unit; the diagnostics are collected whatever the outcome. */
	fe_test_parse(&unit);
	read_diagnostics(&unit, diagnostics);

	/* The expression is the last statement of the body, and its root is the typed tree. */
	body = fe_test_function_body(&unit, "fe_test_expression");
	if (body == NULL || body->item_count == 0) {
		fe_test_close(&unit);
		return -1;
	}

	last = body->items[body->item_count - 1];
	if (last->kind != FE_S_EXPR || last->expr == NULL || last->expr->type == NULL) {
		fe_test_close(&unit);
		return -1;
	}

	/* Writes the type of the root. */
	fe_type_print(last->expr->type, type_text);
	fe_test_close(&unit);

	/* Succeeded: the type is written. */
	return 0;
}

/*
 * Returns the number of errors the unit reported.
 */
unsigned long
fe_test_error_count(
	const struct fe_test_unit *unit)
{
	return unit->diag.error_count;
}

/*
 * Tells whether the unit's diagnostics contain text: 1 or 0.
 */
int
fe_test_diag_contains(
	const struct fe_test_unit *unit,
	const char *text)
{
	struct zc_buf contents;
	unsigned char chunk[512];
	const char *found;
	size_t count;
	int status;

	zc_buf_init(&contents);

	/* Reads back everything written to the diagnostics file so far. */
	status = fflush(unit->diag.stream);
	if (status != 0) {
		zc_buf_free(&contents);
		return 0;
	}

	status = fseek(unit->diag.stream, 0, SEEK_SET);
	if (status != 0) {
		zc_buf_free(&contents);
		return 0;
	}

	for (;;) {
		count = fread(chunk, 1, sizeof(chunk), unit->diag.stream);
		if (count == 0)
			break;

		zc_buf_append(&contents, chunk, count);
	}

	/* Puts the write position back at the end, where the next message goes. */
	status = fseek(unit->diag.stream, 0, SEEK_END);
	if (status != 0) {
		zc_buf_free(&contents);
		return 0;
	}

	/* Looks for the text in what was read. */
	zc_buf_putc(&contents, 0);
	found = strstr((const char *)contents.data, text);
	zc_buf_free(&contents);
	if (found == NULL)
		return 0;

	/* Succeeded: the text is in the diagnostics. */
	return 1;
}

/*
 * Frees everything the unit holds.
 */
void
fe_test_close(
	struct fe_test_unit *unit)
{
	/* Closes the preprocessor and what it read from. */
	if (unit->pp != NULL)
		pp_close(unit->pp);

	pp_options_free(&unit->pp_options);

	/* Frees the context with its tables and arena, or just the arena a lexer-only unit has. */
	if (unit->ctx.file_scope != NULL)
		fe_ctx_free(&unit->ctx);
	else
		zc_arena_free(&unit->ctx.arena);

	/* Frees the module when the unit made one. */
	if (unit->module.target != NULL)
		ir_module_free(&unit->module);

	/* Closes the diagnostics file and frees the buffer. */
	if (unit->diag.stream != NULL)
		fclose(unit->diag.stream);

	zc_buf_free(&unit->diag_text);

	/* Leaves the unit empty, so a second close does nothing. */
	memset(unit, 0, sizeof(*unit));
}

/* Appends everything written to the diagnostics file so far to out, with a NUL after it that is not counted. */
static void
read_diagnostics(
	struct fe_test_unit *unit,
	struct zc_buf *out)
{
	unsigned char chunk[512];
	size_t count;
	int status;

	/* Reads back from the start of the diagnostics file. */
	status = fflush(unit->diag.stream);
	if (status != 0)
		return;

	status = fseek(unit->diag.stream, 0, SEEK_SET);
	if (status != 0)
		return;

	for (;;) {
		count = fread(chunk, 1, sizeof(chunk), unit->diag.stream);
		if (count == 0)
			break;

		zc_buf_append(out, chunk, count);
	}

	/* Puts the write position back at the end, where the next message goes, and ends the text. */
	fseek(unit->diag.stream, 0, SEEK_END);
	zc_buf_putc(out, 0);
	out->length--;
}

/* Returns the directory of a tree path relative to this source file, made once and kept in *cache. */
static const char *
tree_directory(
	char **cache,
	const char *relative)
{
	char *directory;

	/* Finds the directory from the path of this source file the first time. */
	if (*cache == NULL) {
		directory = zc_path_dirname(__FILE__);
		*cache = zc_path_join(directory, relative);
		free(directory);
	}

	/* Succeeded: the directory. */
	return *cache;
}

/* Opens source for preprocessing in a fresh unit with the diagnostics collected in a file: 0, or -1. */
static int
unit_open(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	int with_headers)
{
	FILE *stream;
	char *text;
	size_t length;
	const char **directory;

	/* Starts from a unit with nothing in it. */
	memset(unit, 0, sizeof(*unit));
	zc_buf_init(&unit->diag_text);

	/* Finds the target by name. */
	unit->target = zc_target_find(target);
	if (unit->target == NULL)
		return -1;

	/* Collects the diagnostics in a temporary file, which fe_test_diag_contains reads back. */
	stream = tmpfile();
	if (stream == NULL)
		return -1;

	zc_diag_init(&unit->diag, "cc", stream);

	/* Ends the text with a new-line, so the preprocessor does not warn about a file without one. */
	length = strlen(source);
	text = zc_xmalloc(length + 2);
	memcpy(text, source, length);
	if (length == 0 || text[length - 1] != '\n') {
		text[length] = '\n';
		length++;
	}

	text[length] = '\0';

	/* Never searches the host's headers; the tree's own come in as system headers when asked for. */
	pp_options_init(&unit->pp_options, unit->target);
	unit->pp_options.no_standard_includes = 1;
	if (with_headers != 0) {
		directory = zc_vec_push(&unit->pp_options.system_dirs);
		*directory = tree_directory(&libc_directory, "../../../../../include/libc");
		directory = zc_vec_push(&unit->pp_options.system_dirs);
		*directory = tree_directory(&include_directory, "../../../../../include");
	}

	/* Opens the source for preprocessing. */
	unit->pp = pp_open_memory(&unit->pp_options, "test.c", text, length, &unit->diag);
	free(text);
	if (unit->pp == NULL) {
		fe_test_close(unit);
		return -1;
	}

	/* Succeeded: the unit has its preprocessor. */
	return 0;
}
