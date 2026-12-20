/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of scopes and name spaces, and of the context that holds them.
 *
 * The expected behavior is that of C90 6.1.2.1 (an identifier is visible from
 * its declaration to the end of its scope, and an inner declaration hides an
 * outer one of the same name), 6.1.2.2 (one entity for every declaration of
 * an identifier with linkage) and 6.1.2.3 (labels, tags and ordinary
 * identifiers are separate name spaces).
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * The names of the three targets, whose contexts each have their own va_list type.
 */
static const char *const target_names[] = { "x86_64", "arm64", "riscv64" };

static int open_unit(struct fe_test_unit *unit, const char *target);

/* Opens a unit with no source for target, which is the context the scopes are made in. */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *target)
{
	int status;

	/* The unit has a context with its file scope. */
	status = fe_test_open(unit, target, "", 0);
	CHECK_I64(status, 0);

	/* Succeeded: whether the unit opened. */
	return status;
}

/* Checks scope shadow. */
static void
test_scope_shadow(void)
{
	struct fe_test_unit unit;
	struct fe_symbol *outer;
	struct fe_symbol *inner;
	struct fe_symbol *other;
	struct fe_symbol *deepest;
	struct fe_symbol *again;
	struct zc_loc place;

	open_unit(&unit, "x86_64");
	place.file = "a.c";
	place.line = 3;
	place.column = 5;

	/* The file scope is open from the start, outermost, at depth 0. */
	CHECK(unit.ctx.scope != NULL);
	CHECK(unit.ctx.scope == unit.ctx.file_scope);
	CHECK_U64(unit.ctx.scope->kind, FE_SCOPE_FILE);
	CHECK_U64(unit.ctx.scope->depth, 0);
	CHECK(unit.ctx.scope->parent == NULL);

	/* A new symbol has the name, the kind and the place, and everything else is zero. */
	outer = fe_scope_declare(&unit.ctx, "x", FE_SYM_OBJECT, &place);
	CHECK_STR(outer->name, "x");
	CHECK_U64(outer->kind, FE_SYM_OBJECT);
	CHECK_U64(outer->loc.line, 3);
	CHECK_U64(outer->loc.column, 5);
	CHECK_U64(outer->storage, FE_SC_NONE);
	CHECK_U64(outer->linkage, FE_LINK_NONE);
	CHECK(outer->shadowed == NULL);
	CHECK(outer->entity == NULL);
	CHECK_I64(outer->defined, 0);
	CHECK(fe_scope_lookup(&unit.ctx, "x") == outer);
	CHECK(fe_scope_lookup_current(&unit.ctx, "x") == outer);
	CHECK(fe_scope_lookup(&unit.ctx, "y") == NULL);
	CHECK(fe_scope_lookup_current(&unit.ctx, "y") == NULL);

	/* A block scope sees the outer name, but its own table does not hold it. */
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	CHECK_U64(unit.ctx.scope->kind, FE_SCOPE_BLOCK);
	CHECK_U64(unit.ctx.scope->depth, 1);
	CHECK(unit.ctx.scope->parent == unit.ctx.file_scope);
	CHECK(fe_scope_lookup(&unit.ctx, "x") == outer);
	CHECK(fe_scope_lookup_current(&unit.ctx, "x") == NULL);

	/* An inner declaration hides the outer one and remembers it. */
	inner = fe_scope_declare(&unit.ctx, "x", FE_SYM_OBJECT, NULL);
	CHECK(inner != outer);
	CHECK(inner->shadowed == outer);
	CHECK(fe_scope_lookup(&unit.ctx, "x") == inner);
	CHECK(fe_scope_lookup_current(&unit.ctx, "x") == inner);

	/* A name only the inner scope declares. */
	other = fe_scope_declare(&unit.ctx, "y", FE_SYM_OBJECT, NULL);
	CHECK(other->shadowed == NULL);
	CHECK(fe_scope_lookup(&unit.ctx, "y") == other);

	/* A prototype scope inside the block, which hides y again. */
	fe_scope_push(&unit.ctx, FE_SCOPE_PROTOTYPE);
	CHECK_U64(unit.ctx.scope->kind, FE_SCOPE_PROTOTYPE);
	CHECK_U64(unit.ctx.scope->depth, 2);
	CHECK(fe_scope_lookup(&unit.ctx, "x") == inner);
	deepest = fe_scope_declare(&unit.ctx, "y", FE_SYM_OBJECT, NULL);
	CHECK(deepest->shadowed == other);
	CHECK(fe_scope_lookup(&unit.ctx, "y") == deepest);

	/* Leaving a scope brings back what it hid. */
	fe_scope_pop(&unit.ctx);
	CHECK_U64(unit.ctx.scope->depth, 1);
	CHECK(fe_scope_lookup(&unit.ctx, "y") == other);
	CHECK(fe_scope_lookup(&unit.ctx, "x") == inner);

	fe_scope_pop(&unit.ctx);
	CHECK(unit.ctx.scope == unit.ctx.file_scope);
	CHECK(fe_scope_lookup(&unit.ctx, "y") == NULL);
	CHECK(fe_scope_lookup(&unit.ctx, "x") == outer);

	/* The symbols outlive their scope: the syntax tree keeps pointing at them. */
	CHECK_STR(inner->name, "x");
	CHECK_STR(deepest->name, "y");

	/* The same name declared twice in one scope: the later one is found and nothing is checked here. */
	again = fe_scope_declare(&unit.ctx, "x", FE_SYM_FUNCTION, NULL);
	CHECK(again != outer);
	CHECK(fe_scope_lookup_current(&unit.ctx, "x") == again);
	CHECK(again->shadowed == NULL);
	CHECK_U64(again->kind, FE_SYM_FUNCTION);

	/* A scope opened and closed again leaves no trace: many times over. */
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	fe_scope_declare(&unit.ctx, "z", FE_SYM_OBJECT, NULL);
	fe_scope_pop(&unit.ctx);
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	CHECK(fe_scope_lookup(&unit.ctx, "z") == NULL);
	fe_scope_pop(&unit.ctx);

	fe_test_close(&unit);
}

/* Checks scope tags. */
static void
test_scope_tags(void)
{
	struct fe_test_unit unit;
	struct fe_record *record;
	struct fe_record *inner_record;
	struct fe_record *other_record;
	struct fe_symbol *object;
	struct fe_symbol *tag;
	struct fe_symbol *inner_tag;
	struct fe_symbol *other_tag;
	struct zc_loc place;

	open_unit(&unit, "x86_64");
	place.file = "a.c";
	place.line = 7;
	place.column = 1;

	/* A tag and an ordinary identifier of the same name live side by side. */
	object = fe_scope_declare(&unit.ctx, "S", FE_SYM_OBJECT, NULL);
	record = fe_record_new(&unit.ctx, FE_TY_STRUCT, "S", &place);
	tag = fe_scope_declare_tag(&unit.ctx, record, &place);
	CHECK_U64(tag->kind, FE_SYM_TAG);
	CHECK_STR(tag->name, "S");
	CHECK(tag->record == record);
	CHECK(tag->type == record->type);
	CHECK_U64(tag->loc.line, 7);
	CHECK(tag->shadowed == NULL);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "S", 0) == tag);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "S", 1) == tag);
	CHECK(fe_scope_lookup(&unit.ctx, "S") == object);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "T", 0) == NULL);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "T", 1) == NULL);

	/* The tag is not an ordinary identifier, and an ordinary identifier is not a tag. */
	object = fe_scope_declare(&unit.ctx, "T", FE_SYM_OBJECT, NULL);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "T", 0) == NULL);
	other_record = fe_record_new(&unit.ctx, FE_TY_UNION, "U", NULL);
	other_tag = fe_scope_declare_tag(&unit.ctx, other_record, NULL);
	CHECK(fe_scope_lookup(&unit.ctx, "U") == NULL);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "U", 0) == other_tag);

	/* An inner scope sees the outer tag, but only the outer scope holds it. */
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "S", 0) == tag);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "S", 1) == NULL);

	/* A tag declared inside hides the outer one and remembers it. */
	inner_record = fe_record_new(&unit.ctx, FE_TY_STRUCT, "S", NULL);
	inner_tag = fe_scope_declare_tag(&unit.ctx, inner_record, NULL);
	CHECK(inner_tag != tag);
	CHECK(inner_tag->shadowed == tag);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "S", 0) == inner_tag);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "S", 1) == inner_tag);
	CHECK(inner_tag->record != tag->record);

	/* The ordinary S is not hidden by the inner tag. */
	CHECK(fe_scope_lookup(&unit.ctx, "S") != NULL);

	/* Leaving the scope brings the outer tag back. */
	fe_scope_pop(&unit.ctx);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "S", 0) == tag);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "S", 1) == tag);
	CHECK(inner_tag->record == inner_record);

	/* A tag declared in an inner scope is gone with it. */
	fe_scope_push(&unit.ctx, FE_SCOPE_PROTOTYPE);
	inner_record = fe_record_new(&unit.ctx, FE_TY_ENUM, "N", NULL);
	fe_scope_declare_tag(&unit.ctx, inner_record, NULL);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "N", 0) != NULL);
	fe_scope_pop(&unit.ctx);
	CHECK(fe_scope_lookup_tag(&unit.ctx, "N", 0) == NULL);

	fe_test_close(&unit);
}

/* Checks scope typedef rule. */
static void
test_scope_typedef_rule(void)
{
	struct fe_test_unit unit;
	struct fe_symbol *name;
	struct fe_symbol *object;

	open_unit(&unit, "x86_64");

	/* A name no declaration mentions is not a typedef name. */
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "T"), 0);

	/* A typedef declaration makes the name a type name. */
	name = fe_scope_declare(&unit.ctx, "T", FE_SYM_TYPEDEF, NULL);
	CHECK_U64(name->kind, FE_SYM_TYPEDEF);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "T"), 1);

	/* Other kinds of declaration do not. */
	fe_scope_declare(&unit.ctx, "o", FE_SYM_OBJECT, NULL);
	fe_scope_declare(&unit.ctx, "f", FE_SYM_FUNCTION, NULL);
	fe_scope_declare(&unit.ctx, "k", FE_SYM_ENUM_CONST, NULL);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "o"), 0);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "f"), 0);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "k"), 0);

	/* An inner scope still sees it. */
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "T"), 1);

	/* An object of the same name declared inside hides the typedef (C90 6.1.2.1). */
	object = fe_scope_declare(&unit.ctx, "T", FE_SYM_OBJECT, NULL);
	CHECK(object->shadowed == name);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "T"), 0);

	/* A scope deeper than that, which does not declare it, still sees the object. */
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "T"), 0);
	fe_scope_pop(&unit.ctx);

	/* Leaving the scope that hid it makes the name a type name again. */
	fe_scope_pop(&unit.ctx);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "T"), 1);

	/* The other way round: a typedef inside hides an outer object. */
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "o"), 0);
	fe_scope_declare(&unit.ctx, "o", FE_SYM_TYPEDEF, NULL);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "o"), 1);
	fe_scope_pop(&unit.ctx);
	CHECK_I64(fe_is_typedef_name(&unit.ctx, "o"), 0);

	fe_test_close(&unit);
}

/* Checks scope labels. */
static void
test_scope_labels(void)
{
	struct fe_test_unit unit;
	struct fe_function first_function;
	struct fe_function second_function;
	struct fe_symbol *label;
	struct fe_symbol *again;
	struct fe_symbol *other;
	struct fe_symbol *second_label;
	struct zc_loc place;

	open_unit(&unit, "x86_64");
	place.file = "a.c";
	place.line = 12;
	place.column = 2;

	/* The labels of a function are in a table of the function. */
	memset(&first_function, 0, sizeof(first_function));
	zc_hash_init(&first_function.labels);
	unit.ctx.function = &first_function;

	/* The first mention makes the label; it is not yet defined. */
	label = fe_label_lookup(&unit.ctx, "done", &place);
	CHECK_U64(label->kind, FE_SYM_LABEL);
	CHECK_STR(label->name, "done");
	CHECK_U64(label->loc.line, 12);
	CHECK_I64(label->label_defined, 0);
	CHECK_U64(label->label_block, 0);

	/* The same name is the same label, wherever in the function. */
	again = fe_label_lookup(&unit.ctx, "done", NULL);
	CHECK(again == label);
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	again = fe_label_lookup(&unit.ctx, "done", NULL);
	CHECK(again == label);

	/* Another name is another label. */
	other = fe_label_lookup(&unit.ctx, "retry", NULL);
	CHECK(other != label);
	CHECK_STR(other->name, "retry");

	/* Labels are their own name space: an object may have the same name, and the labels are not found as objects. */
	fe_scope_declare(&unit.ctx, "done", FE_SYM_OBJECT, NULL);
	CHECK(fe_scope_lookup(&unit.ctx, "retry") == NULL);
	CHECK(fe_label_lookup(&unit.ctx, "done", NULL) == label);
	CHECK(fe_scope_lookup(&unit.ctx, "done") != label);
	fe_scope_pop(&unit.ctx);

	/* Another function has its own labels. */
	memset(&second_function, 0, sizeof(second_function));
	zc_hash_init(&second_function.labels);
	unit.ctx.function = &second_function;
	second_label = fe_label_lookup(&unit.ctx, "done", NULL);
	CHECK(second_label != label);
	CHECK(fe_label_lookup(&unit.ctx, "retry", NULL) != other);

	unit.ctx.function = NULL;
	zc_hash_free(&first_function.labels);
	zc_hash_free(&second_function.labels);
	fe_test_close(&unit);
}

/* Checks scope entities. */
static void
test_scope_entities(void)
{
	struct fe_test_unit unit;
	struct fe_symbol *function;
	struct fe_symbol *block_declaration;
	struct fe_symbol *replacement;

	open_unit(&unit, "x86_64");

	/* A name nobody declared with linkage has no entity. */
	CHECK(fe_scope_entity(&unit.ctx, "f") == NULL);

	/* A symbol recorded as the entity of its name is found by name, and is its own entity. */
	function = fe_scope_declare(&unit.ctx, "f", FE_SYM_FUNCTION, NULL);
	function->linkage = FE_LINK_EXTERNAL;
	CHECK(function->entity == NULL);
	fe_scope_set_entity(&unit.ctx, function);
	CHECK(fe_scope_entity(&unit.ctx, "f") == function);
	CHECK(function->entity == function);
	CHECK(fe_scope_entity(&unit.ctx, "g") == NULL);

	/* A declaration inside a block, extern, finds the same entity (C90 6.1.2.2). */
	fe_scope_push(&unit.ctx, FE_SCOPE_BLOCK);
	block_declaration = fe_scope_declare(&unit.ctx, "f", FE_SYM_FUNCTION, NULL);
	block_declaration->linkage = FE_LINK_EXTERNAL;
	block_declaration->entity = fe_scope_entity(&unit.ctx, "f");
	CHECK(block_declaration->entity == function);
	CHECK(fe_scope_entity(&unit.ctx, "f") == function);
	fe_scope_pop(&unit.ctx);

	/* The table of entities is the translation unit's, not a scope's. */
	CHECK(fe_scope_entity(&unit.ctx, "f") == function);

	/* Recording another symbol of the name makes it the entity. */
	replacement = fe_scope_declare(&unit.ctx, "f", FE_SYM_FUNCTION, NULL);
	fe_scope_set_entity(&unit.ctx, replacement);
	CHECK(fe_scope_entity(&unit.ctx, "f") == replacement);
	CHECK(replacement->entity == replacement);

	/* A symbol that has an entity already keeps it. */
	function = fe_scope_declare(&unit.ctx, "h", FE_SYM_OBJECT, NULL);
	function->entity = replacement;
	fe_scope_set_entity(&unit.ctx, function);
	CHECK(function->entity == replacement);
	CHECK(fe_scope_entity(&unit.ctx, "h") == function);

	fe_test_close(&unit);
}

/* Checks the context that fe_test_open makes: the basic types, the va_list type and the options. */
static void
test_scope_context(void)
{
	struct fe_test_unit unit;
	const struct fe_type *type;
	const struct fe_record *record;
	const struct fe_token *token;
	struct fe_options options;
	unsigned index;
	unsigned kind;
	int status;

	/* The options start as C89 with the extensions silent, and only _Bool allowed. */
	memset(&options, 0xff, sizeof(options));
	fe_options_init(&options);
	CHECK_U64(options.standard, FE_STD_C89);
	CHECK_I64(options.pedantic, 0);
	CHECK_I64(options.pedantic_errors, 0);
	CHECK_I64(options.allow_bool, 1);
	CHECK_I64(options.warn_all, 0);
	CHECK_I64(options.syntax_only, 0);
	CHECK_I64(options.no_codegen, 0);
	CHECK(options.test_hook == NULL);
	CHECK(options.test_hook_argument == NULL);

	for (index = 0; index < ZC_COUNTOF(target_names); index++) {
		open_unit(&unit, target_names[index]);

		/* Every basic kind has its shared node, which is its own plain version. */
		for (kind = (unsigned)FE_TY_VOID; kind <= (unsigned)FE_TY_LDOUBLE; kind++) {
			type = unit.ctx.basic[kind];
			CHECK(type != NULL);
			if (type == NULL)
				continue;

			CHECK_U64(type->kind, kind);
			CHECK_U64(type->quals, 0);
			CHECK(type->unqualified == type);
		}

		CHECK(unit.ctx.basic[FE_TY_POINTER] == NULL);
		CHECK(unit.ctx.basic[FE_TY_COMPLEX_FLOAT] != NULL);
		CHECK(unit.ctx.basic[FE_TY_COMPLEX_LDOUBLE] != NULL);
		CHECK(fe_type_basic(&unit.ctx, FE_TY_INT) == unit.ctx.basic[FE_TY_INT]);

		/* The tables start empty and the file scope is open. */
		CHECK_U64(unit.ctx.file_symbols.count, 0);
		CHECK(unit.ctx.entities.slot_count == 0);
		CHECK(unit.ctx.function == NULL);
		CHECK(unit.ctx.module == &unit.module);
		CHECK(unit.ctx.target == unit.target);
		CHECK(unit.ctx.scope == unit.ctx.file_scope);
		CHECK(unit.ctx.size_type == unit.ctx.basic[FE_TY_ULONG]);
		CHECK(unit.ctx.ptrdiff_type == unit.ctx.basic[FE_TY_LONG]);

		fe_test_close(&unit);
	}

	/* The x86_64 va_list is an array of one struct of 24 bytes (gp_offset, fp_offset, overflow_arg_area, reg_save_area). */
	open_unit(&unit, "x86_64");
	type = unit.ctx.va_list_type;
	CHECK_U64(type->kind, FE_TY_ARRAY);
	CHECK_U64(type->array_length, 1);
	CHECK_I64(type->array_complete, 1);
	CHECK_U64(type->base->kind, FE_TY_STRUCT);
	record = type->base->record;
	CHECK(record->tag == NULL);
	CHECK_U64(record->size, 24);
	CHECK_U64(record->align, 8);
	CHECK_U64(record->member_count, 4);
	CHECK_U64(record->members[0].offset, 0);
	CHECK_U64(record->members[1].offset, 4);
	CHECK_U64(record->members[2].offset, 8);
	CHECK_U64(record->members[3].offset, 16);
	CHECK_U64(record->members[0].type->kind, FE_TY_UINT);
	CHECK_U64(record->members[1].type->kind, FE_TY_UINT);
	CHECK_U64(record->members[2].type->kind, FE_TY_POINTER);
	CHECK_U64(record->members[3].type->kind, FE_TY_POINTER);
	CHECK_U64(fe_type_size(&unit.ctx, type, NULL), 24);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* The arm64 va_list is a struct of 32 bytes (stack, gr_top, vr_top, gr_offs, vr_offs). */
	open_unit(&unit, "arm64");
	type = unit.ctx.va_list_type;
	CHECK_U64(type->kind, FE_TY_STRUCT);
	record = type->record;
	CHECK_U64(record->size, 32);
	CHECK_U64(record->align, 8);
	CHECK_U64(record->member_count, 5);
	CHECK_U64(record->members[0].offset, 0);
	CHECK_U64(record->members[1].offset, 8);
	CHECK_U64(record->members[2].offset, 16);
	CHECK_U64(record->members[3].offset, 24);
	CHECK_U64(record->members[4].offset, 28);
	fe_test_close(&unit);

	/* The riscv64 va_list is a pointer. */
	open_unit(&unit, "riscv64");
	type = unit.ctx.va_list_type;
	CHECK_U64(type->kind, FE_TY_POINTER);
	CHECK_U64(type->base->kind, FE_TY_VOID);
	fe_test_close(&unit);

	/* The i386 and ppc64 va_lists are pointers to char, and the m68k one a pointer to void. */
	open_unit(&unit, "i386");
	type = unit.ctx.va_list_type;
	CHECK_U64(type->kind, FE_TY_POINTER);
	CHECK_U64(type->base->kind, FE_TY_CHAR);
	CHECK_U64(fe_type_size(&unit.ctx, type, NULL), 4);
	fe_test_close(&unit);

	open_unit(&unit, "ppc64");
	type = unit.ctx.va_list_type;
	CHECK_U64(type->kind, FE_TY_POINTER);
	CHECK_U64(type->base->kind, FE_TY_CHAR);
	CHECK_U64(fe_type_size(&unit.ctx, type, NULL), 8);
	fe_test_close(&unit);

	open_unit(&unit, "m68k");
	type = unit.ctx.va_list_type;
	CHECK_U64(type->kind, FE_TY_POINTER);
	CHECK_U64(type->base->kind, FE_TY_VOID);
	CHECK_U64(fe_type_size(&unit.ctx, type, NULL), 4);
	fe_test_close(&unit);

	/* The ppc32 va_list is an array of one struct of 12 bytes (gpr, fpr, reserved, overflow_arg_area, reg_save_area). */
	open_unit(&unit, "ppc32");
	type = unit.ctx.va_list_type;
	CHECK_U64(type->kind, FE_TY_ARRAY);
	CHECK_U64(type->array_length, 1);
	CHECK_I64(type->array_complete, 1);
	CHECK_U64(type->base->kind, FE_TY_STRUCT);
	record = type->base->record;
	CHECK(record->tag == NULL);
	CHECK_U64(record->size, 12);
	CHECK_U64(record->align, 4);
	CHECK_U64(record->member_count, 5);
	CHECK_U64(record->members[0].offset, 0);
	CHECK_U64(record->members[1].offset, 1);
	CHECK_U64(record->members[2].offset, 2);
	CHECK_U64(record->members[3].offset, 4);
	CHECK_U64(record->members[4].offset, 8);
	CHECK_U64(record->members[0].type->kind, FE_TY_UCHAR);
	CHECK_U64(record->members[1].type->kind, FE_TY_UCHAR);
	CHECK_U64(record->members[2].type->kind, FE_TY_USHORT);
	CHECK_U64(record->members[3].type->kind, FE_TY_POINTER);
	CHECK_U64(record->members[4].type->kind, FE_TY_POINTER);
	CHECK_U64(fe_type_size(&unit.ctx, type, NULL), 12);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* Flags choose the options of the unit. */
	status = fe_test_open(&unit, "x86_64", "int x;", FE_TEST_SYNTAX_ONLY | FE_TEST_PEDANTIC | FE_TEST_NO_BOOL | FE_TEST_WALL);
	CHECK_I64(status, 0);
	CHECK_I64(unit.options.syntax_only, 1);
	CHECK_I64(unit.options.pedantic, 1);
	CHECK_I64(unit.options.allow_bool, 0);
	CHECK_I64(unit.options.warn_all, 1);
	CHECK_I64(unit.options.no_codegen, 0);
	CHECK_I64(unit.options.pedantic_errors, 0);
	fe_test_close(&unit);

	status = fe_test_open(&unit, "x86_64", "int x;", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	CHECK_I64(unit.options.no_codegen, 1);
	CHECK_I64(unit.options.syntax_only, 0);
	CHECK_I64(unit.options.allow_bool, 1);

	/* The token source is ready: the first token of the source is the keyword int. */
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_KEYWORD);
	CHECK_U64(token->keyword, FE_KW_INT);
	CHECK_I64(token->from_system_header, 0);
	fe_test_close(&unit);

	/* The tree's own headers are found, as system headers: the first token of stddef.h is typedef. */
	status = fe_test_open(&unit, "x86_64", "#include <stddef.h>\nint x;", 0);
	CHECK_I64(status, 0);
	token = fe_peek(&unit.ctx.lexer, 0);
	CHECK_U64(token->kind, FE_T_KEYWORD);
	CHECK_U64(token->keyword, FE_KW_TYPEDEF);
	CHECK_I64(token->from_system_header, 1);
	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* A unit that failed to open because of the target name has nothing to close. */
	status = fe_test_open(&unit, "no-such-target", "", 0);
	CHECK_I64(status, -1);
	fe_test_close(&unit);
}

/* Checks the diagnostics of extensions. */
static void
test_scope_extension(void)
{
	struct fe_test_unit unit;
	struct zc_loc place;

	open_unit(&unit, "x86_64");
	place.file = "a.c";
	place.line = 1;
	place.column = 1;

	/* Without -pedantic an extension is accepted silently. */
	fe_extension(&unit.ctx, &place, 0, FE_EXT_LONG_LONG, "long long");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_STATIC_ASSERT, "_Static_assert");
	CHECK_U64(unit.diag.warning_count, 0);
	CHECK_U64(unit.diag.error_count, 0);

	/* -pedantic warns, once for each kind of extension. */
	unit.options.pedantic = 1;
	fe_extension(&unit.ctx, &place, 0, FE_EXT_LONG_LONG, "long long");
	CHECK_U64(unit.diag.warning_count, 1);
	CHECK_I64(fe_test_diag_contains(&unit, "ISO C90 does not support long long"), 1);
	fe_extension(&unit.ctx, &place, 0, FE_EXT_LONG_LONG, "long long");
	CHECK_U64(unit.diag.warning_count, 1);
	fe_extension(&unit.ctx, &place, 0, FE_EXT_STATIC_ASSERT, "_Static_assert");
	CHECK_U64(unit.diag.warning_count, 2);
	fe_extension(&unit.ctx, &place, 0, FE_EXT_BOOL, "_Bool");
	CHECK_U64(unit.diag.warning_count, 3);
	fe_extension(&unit.ctx, &place, 0, FE_EXT_INLINE, "inline");
	CHECK_U64(unit.diag.warning_count, 4);
	CHECK_U64(unit.diag.error_count, 0);

	/* An extension spelled with a reserved name is not reported, nor are the ones that only exist in such spellings. */
	fe_extension(&unit.ctx, &place, 0, FE_EXT_INLINE, "__inline");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_ATTRIBUTE, "__attribute__");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_RESTRICT, "__restrict");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_BUILTIN, "__builtin_va_list");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_EXTENSION, "__extension__");
	CHECK_U64(unit.diag.warning_count, 4);

	/* A token from a system header is never reported. */
	fe_extension(&unit.ctx, &place, 1, FE_EXT_EMPTY_TU, "an empty translation unit");
	fe_extension(&unit.ctx, &place, 1, FE_EXT_ANON_MEMBER, "an unnamed member");
	CHECK_U64(unit.diag.warning_count, 4);

	/* Another kind that is not reserved. */
	fe_extension(&unit.ctx, &place, 0, FE_EXT_FLEXIBLE_MEMBER, "a flexible array member");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_ENUM_COMMA, "a comma at the end of an enumerator list");
	CHECK_U64(unit.diag.warning_count, 6);

	/* -pedantic-errors makes every use an error, except in a system header and for the reserved spellings. */
	unit.options.pedantic_errors = 1;
	fe_extension(&unit.ctx, &place, 0, FE_EXT_LONG_LONG, "long long");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_LONG_LONG, "long long");
	CHECK_U64(unit.diag.error_count, 2);
	CHECK_U64(unit.diag.warning_count, 6);
	fe_extension(&unit.ctx, &place, 1, FE_EXT_LONG_LONG, "long long");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_ATTRIBUTE, "__attribute__");
	fe_extension(&unit.ctx, &place, 0, FE_EXT_INLINE, "__inline__");
	CHECK_U64(unit.diag.error_count, 2);
	fe_test_close(&unit);

	/* An extension of C89 is no extension of the later standards. */
	open_unit(&unit, "x86_64");
	unit.options.pedantic = 1;
	unit.options.standard = FE_STD_C99;
	fe_extension(&unit.ctx, &place, 0, FE_EXT_LONG_LONG, "long long");
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_scope_shadow();
	test_scope_tags();
	test_scope_typedef_rule();
	test_scope_labels();
	test_scope_entities();
	test_scope_context();
	test_scope_extension();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_scope");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
