/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The flow of one translation: the context with its basic types and the
 * target's va_list type, the external declarations, the completion of
 * tentative definitions (C90 6.7.2), the IR of the kept function bodies,
 * the unused-symbol warnings, and the diagnostics of extensions.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

static void build_basic_types(struct fe_ctx *ctx);
static void build_va_list_type(struct fe_ctx *ctx);
static void predeclare_typedef(struct fe_ctx *ctx, const char *name, const struct fe_type *type);
static struct fe_type *basic_node(struct fe_ctx *ctx, enum fe_type_kind kind);
static void va_list_member(struct fe_member *members, unsigned index, const char *name, const struct fe_type *type);
static int finish_translation_unit(struct fe_ctx *ctx);
static int check_symbol_names(struct fe_ctx *ctx);
static int resolve_aliases(struct fe_ctx *ctx, int bind);
static void apply_default_visibility(struct fe_ctx *ctx);
static int finish_object(struct fe_ctx *ctx, struct fe_symbol *entity);
static void emit_init_entry(struct fe_ctx *ctx, const struct fe_symbol *entity, int is_destructor);
static int emit_functions(struct fe_ctx *ctx);
static void mark_reached(struct fe_ctx *ctx);
static void warn_undefined_static(struct fe_ctx *ctx);
static void warn_unused(struct fe_ctx *ctx);
static int extension_is_standard(enum fe_standard standard, unsigned extension);
static void skip_nested(struct fe_ctx *ctx);

/*
 * Sets the default options: C89 with the E1 extensions accepted silently, _Bool accepted, no -Wall, everything else 0.
 */
void
fe_options_init(
	struct fe_options *options)
{
	/* Everything off, which is C89 with the extensions accepted silently. */
	memset(options, 0, sizeof(*options));
	options->standard = FE_STD_C89;

	/* _Bool is accepted in C89 as an extension unless a test turns it off. */
	options->allow_bool = 1;
}

/*
 * Translates one translation unit from pp into module.
 *
 * The unit is read and checked first.  Only a unit that read without an
 * error goes on to its tentative definitions and the IR of its functions,
 * and the finished module is checked against the IR rules, which a front end
 * that works never breaks.
 */
int
fe_translate(
	const struct fe_options *options,
	struct pp_state *pp,
	struct ir_module *module,
	struct zc_diag *diag)
{
	struct fe_ctx ctx;
	unsigned long errors_before;
	int failed;
	int status;

	errors_before = diag->error_count;

	/* Makes the context the translation works in. */
	status = fe_ctx_init(&ctx, options, pp, module, diag);
	if (status != 0)
		return -1;

	/* Reads and checks the external declarations. */
	failed = 0;
	status = fe_parse_translation_unit(&ctx);
	if (status != 0)
		failed = 1;

	/* Every level the parser opened was closed; a miss is the front end's own mistake. */
	if (ctx.nesting != 0)
		zc_internal_error(__FILE__, __LINE__, "nesting count not back to 0");

	/* The syntax-only mode stops after the reading; the other modes finish the unit when it read cleanly. */
	if (failed == 0 &&
	    options->syntax_only == 0 &&
	    diag->error_count == errors_before) {
		status = finish_translation_unit(&ctx);
		if (status != 0)
			failed = 1;
	}

	/* The 128-bit integers are split into 64-bit halves here, so that no later stage sees one. */
	if (failed == 0 &&
	    options->syntax_only == 0 &&
	    diag->error_count == errors_before) {
		status = ir_wide_run(module);
		if (status != 0)
			failed = 1;
	}

	/* A module the front end made must satisfy the IR rules; a violation is the front end's own mistake. */
	if (failed == 0 &&
	    options->syntax_only == 0 &&
	    diag->error_count == errors_before) {
		status = ir_verify(module, diag);
		if (status != 0)
			zc_internal_error(__FILE__, __LINE__, "the front end made IR that does not verify");
	}

	/* The types, the tree and the symbols end with the translation; the module keeps what it made. */
	fe_ctx_free(&ctx);

	/* Reports whether any error was diagnosed. */
	if (failed != 0 || diag->error_count != errors_before)
		return -1;

	/* Succeeded: the unit is in the module. */
	return 0;
}

/*
 * Initializes a translation context: arena, lexer, basic types, va_list type and file scope: 0, or -1 after a diagnostic.
 */
int
fe_ctx_init(
	struct fe_ctx *ctx,
	const struct fe_options *options,
	struct pp_state *pp,
	struct ir_module *module,
	struct zc_diag *diag)
{
	/* Starts from a context with nothing in it, which borrows the options, the preprocessor, the module and the sink. */
	memset(ctx, 0, sizeof(*ctx));
	ctx->options = options;
	ctx->diag = diag;
	ctx->target = module->target;
	ctx->pp = pp;
	ctx->module = module;

	/* The file the unit starts in is its own file; the preprocessor has it open before the first token is read. */
	ctx->main_file = pp_presumed_file(pp);

	/* The arena holds the types, the syntax tree and the symbols until the translation ends. */
	zc_arena_init(&ctx->arena, 0);

	/* The token source reads the preprocessor's output. */
	fe_lexer_init(&ctx->lexer, pp, &ctx->arena, ctx->target, options, diag);

	/* The tables of identifiers with linkage and of the file-scope objects and functions start empty. */
	zc_hash_init(&ctx->entities);
	zc_vec_init(&ctx->file_symbols, sizeof(struct fe_symbol *));
	zc_vec_init(&ctx->toplevel_asm, sizeof(const char *));

	/* The types every declaration needs, then the target's va_list. */
	build_basic_types(ctx);
	build_va_list_type(ctx);

	/* Opens the file scope, where the external declarations go. */
	fe_scope_push(ctx, FE_SCOPE_FILE);

	/*
	 * A target with 128-bit integers also names them __int128_t and
	 * __uint128_t, as GCC and clang do: typedef names rather than keywords,
	 * so that a program may declare them again.
	 */
	if (ctx->target->has_int128 != 0) {
		predeclare_typedef(ctx, "__int128_t", ctx->basic[FE_TY_INT128]);
		predeclare_typedef(ctx, "__uint128_t", ctx->basic[FE_TY_UINT128]);
	}

	/* Succeeded: the context is ready for the parser. */
	return 0;
}

/*
 * Frees a translation context and everything in its arena.
 */
void
fe_ctx_free(
	struct fe_ctx *ctx)
{
	/* Closes the scopes that are still open, innermost first. */
	while (ctx->scope != NULL && ctx->scope != ctx->file_scope)
		fe_scope_pop(ctx);

	/* Frees the file scope's tables; the symbols are in the arena. */
	if (ctx->file_scope != NULL) {
		zc_hash_free(&ctx->file_scope->ordinary);
		zc_hash_free(&ctx->file_scope->tags);
		ctx->file_scope = NULL;
		ctx->scope = NULL;
	}

	/* Frees the context's own tables and then everything in the arena. */
	zc_hash_free(&ctx->entities);
	zc_vec_free(&ctx->file_symbols);
	zc_vec_free(&ctx->toplevel_asm);
	zc_arena_free(&ctx->arena);
}

/*
 * Extension use: nothing, warning, or error per options; never diagnosed in a system header.
 */
void
fe_extension(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	int from_system_header,
	unsigned extension,
	const char *name)
{
	unsigned long bit;
	const char *standard_name;
	int reserved_spelling;
	int is_standard;

	/* A system header or an __extension__ construct may use any extension. */
	if (from_system_header != 0 || ctx->extension_depth != 0)
		return;

	/* A caller that has no word for the construct gets a general one. */
	if (name == NULL)
		name = "this construct";

	/* The later standards take some of these into the language; what a standard has in its own language is no extension there. */
	is_standard = extension_is_standard(ctx->options->standard, extension);
	if (is_standard != 0)
		return;

	/* Only -pedantic and -pedantic-errors ask for a diagnostic. */
	if (ctx->options->pedantic == 0 && ctx->options->pedantic_errors == 0)
		return;

	/* A reserved spelling (starting with two underscores) is never in conflict with the standard, and neither are the extensions that exist only in reserved spellings. */
	reserved_spelling = 0;
	if (extension == FE_EXT_RESTRICT || extension == FE_EXT_ATTRIBUTE ||
	    extension == FE_EXT_BUILTIN || extension == FE_EXT_EXTENSION)
		reserved_spelling = 1;

	/* __int128 is the exception: it names a type the standard does not have, and GCC reports it under -pedantic. */
	if (name != NULL && name[0] == '_' && name[1] == '_' && extension != FE_EXT_INT128)
		reserved_spelling = 1;

	if (reserved_spelling != 0)
		return;

	/* The messages name the standard the diagnostic is against. */
	standard_name = "ISO C90";
	if (ctx->options->standard == FE_STD_C99)
		standard_name = "ISO C99";
	else if (ctx->options->standard == FE_STD_C11)
		standard_name = "ISO C11";
	else if (ctx->options->standard == FE_STD_C17)
		standard_name = "ISO C17";
	else if (ctx->options->standard == FE_STD_C23)
		standard_name = "ISO C23";

	/* With -pedantic-errors every use is an error. */
	if (ctx->options->pedantic_errors != 0) {
		zc_error(ctx->diag, loc, "%s does not support %s", standard_name, name);
		return;
	}

	/* With -pedantic each kind of extension is warned about once. */
	bit = 1UL << extension;
	if ((ctx->extension_warned & bit) != 0)
		return;

	ctx->extension_warned |= bit;
	zc_warning(ctx->diag, loc, "%s does not support %s", standard_name, name);
}

/*
 * Tells whether an extension of C90 is part of the language of a standard: 1 or 0.
 *
 * Values referenced: [C99] 6.4.4.1 (long long), 6.7.3 (restrict), 6.7.4
 * (inline), 6.2.5 (_Bool), 6.7.8 (initializers of aggregates are not limited
 * to constants), 6.7.2.1 (flexible array member), 6.7.2.2 (the comma after
 * the last enumerator), 6.7.2.1p4 (a bit-field of a type the implementation
 * allows); [C17] 6.7.10 (_Static_assert, from C11), 6.7.2.1 (anonymous
 * structures and unions); [C99] 6.9 paragraph 1 (a translation unit has at
 * least one external declaration, in every standard); [C23] 6.4.4.2 (binary
 * constants), 6.7.3.6 (typeof), 6.7.12 (a static assertion may have no
 * message), 6.8.3p1 (a label is a block item), 6.7.13.2 (attribute
 * specifiers), 6.7.3.3 (enum type specifiers).
 */
static int
extension_is_standard(
	enum fe_standard standard,
	unsigned extension)
{
	/* C90 has none of them. */
	if (standard == FE_STD_C89)
		return 0;

	/* The later standards have these. */
	if (extension == FE_EXT_LONG_LONG ||
	    extension == FE_EXT_RESTRICT ||
	    extension == FE_EXT_INLINE ||
	    extension == FE_EXT_BOOL ||
	    extension == FE_EXT_NONCONST_AGG_INIT ||
	    extension == FE_EXT_FLEXIBLE_MEMBER ||
	    extension == FE_EXT_ENUM_COMMA ||
	    extension == FE_EXT_BITFIELD_TYPE)
		return 1;

	/* _Static_assert and anonymous members came with C11. */
	if (standard >= FE_STD_C11) {
		if (extension == FE_EXT_STATIC_ASSERT || extension == FE_EXT_ANON_MEMBER)
			return 1;
	}

	/* C23 has binary constants, typeof, the static assertion without a message, labels before a declaration or a closing brace, attribute specifiers and enum type specifiers. */
	if (standard >= FE_STD_C23) {
		if (extension == FE_EXT_BINARY_CONSTANT ||
		    extension == FE_EXT_TYPEOF ||
		    extension == FE_EXT_STATIC_ASSERT_MESSAGE ||
		    extension == FE_EXT_LABEL_DECLARATION ||
		    extension == FE_EXT_LABEL_AT_END ||
		    extension == FE_EXT_ATTRIBUTE_SPECIFIER ||
		    extension == FE_EXT_ENUM_UNDERLYING)
			return 1;
	}

	/* Everything else stays an extension. */
	return 0;
}

/* Builds the shared basic types and the target-dependent ones. */
static void
build_basic_types(
	struct fe_ctx *ctx)
{
	const struct zc_target *target;
	unsigned kind;
	enum fe_type_kind wchar_kind;

	/* One unqualified node for each basic kind, shared by every declaration. */
	for (kind = (unsigned)FE_TY_VOID; kind <= (unsigned)FE_TY_LDOUBLE; kind++)
		ctx->basic[kind] = basic_node(ctx, (enum fe_type_kind)kind);

	for (kind = (unsigned)FE_TY_COMPLEX_FLOAT; kind <= (unsigned)FE_TY_COMPLEX_LDOUBLE; kind++)
		ctx->basic[kind] = basic_node(ctx, (enum fe_type_kind)kind);

	/* nullptr_t is one shared type too; the bit-precise types are made per width by fe_type_bitint. */
	ctx->basic[FE_TY_NULLPTR] = basic_node(ctx, FE_TY_NULLPTR);

	/* The 128-bit integers, which declaration specifiers name only on the targets that have them. */
	ctx->basic[FE_TY_INT128] = basic_node(ctx, FE_TY_INT128);
	ctx->basic[FE_TY_UINT128] = basic_node(ctx, FE_TY_UINT128);

	/* sizeof gives the unsigned type the target names for size_t and a pointer difference gives its signed type. */
	target = ctx->target;
	if (target->size_type == ZC_CT_INT) {
		ctx->size_type = ctx->basic[FE_TY_UINT];
		ctx->ptrdiff_type = ctx->basic[FE_TY_INT];
	} else if (target->size_type == ZC_CT_LONG) {
		ctx->size_type = ctx->basic[FE_TY_ULONG];
		ctx->ptrdiff_type = ctx->basic[FE_TY_LONG];
	} else {
		zc_internal_error(__FILE__, __LINE__, "the size type of the target is neither int nor long");
	}

	/* wchar_t is the integer type the target names, signed or unsigned as the target says. */
	switch (target->wchar_type) {
	case ZC_CT_SHORT:
		wchar_kind = FE_TY_SHORT;
		if (target->wchar_is_signed == 0)
			wchar_kind = FE_TY_USHORT;
		break;

	case ZC_CT_LONG:
		wchar_kind = FE_TY_LONG;
		if (target->wchar_is_signed == 0)
			wchar_kind = FE_TY_ULONG;
		break;

	default:
		wchar_kind = FE_TY_INT;
		if (target->wchar_is_signed == 0)
			wchar_kind = FE_TY_UINT;
		break;
	}

	ctx->wchar_type = ctx->basic[wchar_kind];
}

/* Declares a typedef name the compiler provides, in the file scope. */
static void
predeclare_typedef(
	struct fe_ctx *ctx,
	const char *name,
	const struct fe_type *type)
{
	struct fe_symbol *symbol;
	struct zc_loc no_place;

	memset(&no_place, 0, sizeof(no_place));
	symbol = fe_scope_declare(ctx, name, FE_SYM_TYPEDEF, &no_place);
	symbol->type = type;
	symbol->storage = FE_SC_TYPEDEF;
	symbol->predeclared = 1;
}

/* Builds the target's va_list type. */
static void
build_va_list_type(
	struct fe_ctx *ctx)
{
	struct fe_member members[5];
	struct fe_record *record;
	const struct fe_type *void_pointer;
	const struct fe_type *unsigned_int;
	const struct fe_type *plain_int;
	struct zc_loc no_place;
	int status;

	/* The parts every layout is made of. */
	void_pointer = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);
	unsigned_int = ctx->basic[FE_TY_UINT];
	plain_int = ctx->basic[FE_TY_INT];
	memset(members, 0, sizeof(members));
	memset(&no_place, 0, sizeof(no_place));

	/* riscv64 and m68k pass the variable arguments through one pointer into the stack. */
	if (ctx->target->arch == ZC_ARCH_RISCV64 || ctx->target->arch == ZC_ARCH_M68K) {
		ctx->va_list_type = void_pointer;
		return;
	}

	/* i386 and ppc64 do the same with a pointer to char. */
	if (ctx->target->arch == ZC_ARCH_I386 || ctx->target->arch == ZC_ARCH_PPC64) {
		ctx->va_list_type = fe_type_pointer(ctx, ctx->basic[FE_TY_CHAR]);
		return;
	}

	/* ppc32 keeps the indexes of the next registers and the two areas; the type is an array of one such struct. */
	if (ctx->target->arch == ZC_ARCH_PPC32) {
		va_list_member(members, 0, "gpr", ctx->basic[FE_TY_UCHAR]);
		va_list_member(members, 1, "fpr", ctx->basic[FE_TY_UCHAR]);
		va_list_member(members, 2, "reserved", ctx->basic[FE_TY_USHORT]);
		va_list_member(members, 3, "overflow_arg_area", void_pointer);
		va_list_member(members, 4, "reg_save_area", void_pointer);
		record = fe_record_new(ctx, FE_TY_STRUCT, NULL, &no_place);
		status = fe_record_complete(ctx, record, members, 5);
		if (status != 0)
			zc_internal_error(__FILE__, __LINE__, "the va_list type of ppc32 cannot be laid out");

		ctx->va_list_type = fe_type_array(ctx, record->type, 1, 1);
		return;
	}

	/* arm64 keeps the stack position and the tops and offsets of the two register save areas. */
	if (ctx->target->arch == ZC_ARCH_ARM64) {
		va_list_member(members, 0, "__stack", void_pointer);
		va_list_member(members, 1, "__gr_top", void_pointer);
		va_list_member(members, 2, "__vr_top", void_pointer);
		va_list_member(members, 3, "__gr_offs", plain_int);
		va_list_member(members, 4, "__vr_offs", plain_int);
		record = fe_record_new(ctx, FE_TY_STRUCT, NULL, &no_place);
		status = fe_record_complete(ctx, record, members, 5);
		if (status != 0)
			zc_internal_error(__FILE__, __LINE__, "the va_list type of arm64 cannot be laid out");

		ctx->va_list_type = record->type;
		return;
	}

	/* x86_64 keeps the offsets of the next register arguments and the two areas; the type is an array of one such struct. */
	va_list_member(members, 0, "gp_offset", unsigned_int);
	va_list_member(members, 1, "fp_offset", unsigned_int);
	va_list_member(members, 2, "overflow_arg_area", void_pointer);
	va_list_member(members, 3, "reg_save_area", void_pointer);
	record = fe_record_new(ctx, FE_TY_STRUCT, NULL, &no_place);
	status = fe_record_complete(ctx, record, members, 4);
	if (status != 0)
		zc_internal_error(__FILE__, __LINE__, "the va_list type of x86_64 cannot be laid out");

	ctx->va_list_type = fe_type_array(ctx, record->type, 1, 1);
}

/* Returns a new unqualified node of a basic kind in the arena. */
static struct fe_type *
basic_node(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	struct fe_type *type;

	/* The node is its own plain version. */
	type = zc_arena_alloc(&ctx->arena, sizeof(*type), 8);
	type->kind = kind;
	type->unqualified = type;

	/* Succeeded: the new node. */
	return type;
}

/* Fills the member at index of a va_list struct with a name and a type; the layout gives the offset. */
static void
va_list_member(
	struct fe_member *members,
	unsigned index,
	const char *name,
	const struct fe_type *type)
{
	struct fe_member *member;

	/* The offset is left to the layout. */
	member = &members[index];
	member->name = name;
	member->type = type;
}

/*
 * Completes the unit: the tentative definitions, the unused-name warnings and the IR of the kept functions.
 *
 * The no_codegen mode makes no IR at all, neither the data of the objects nor
 * the functions, but still checks what the unit leaves open.
 */
static int
finish_translation_unit(
	struct fe_ctx *ctx)
{
	struct fe_symbol *entity;
	const char *text;
	size_t index;
	int failed;
	int status;

	/* Two entities that one symbol name would stand for are an error before any of them is generated. */
	status = check_symbol_names(ctx);
	if (status != 0)
		return -1;

	/* An alias needs its target defined here, and keeps it. */
	status = resolve_aliases(ctx, 0);
	if (status != 0)
		return -1;

	/* A tentative definition that nothing else defined becomes a definition with zero contents (C90 6.7.2); in a header the unit that includes it does that. */
	failed = 0;
	for (index = 0;
	     index < ctx->file_symbols.count && ctx->options->header == 0;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->kind != FE_SYM_OBJECT)
			continue;

		status = finish_object(ctx, entity);
		if (status != 0)
			failed = 1;
	}

	/* The unused names are only worth a warning, and only when -Wall asks. */
	warn_unused(ctx);

	/* A mode without code generation stops here. */
	if (ctx->options->no_codegen != 0) {
		if (failed != 0)
			return -1;

		return 0;
	}

	/* Hands the file-scope asm texts to the module, in source order. */
	for (index = 0;
	     index < ctx->toplevel_asm.count;
	     index++) {
		text = *(const char *const *)zc_vec_at(&ctx->toplevel_asm, index);
		ir_module_add_asm(ctx->module, text, strlen(text));
	}

	/* Generates the IR of the functions the unit defines and keeps. */
	status = emit_functions(ctx);
	if (status != 0)
		failed = 1;

	/* A static function that the generated code refers to needs a body here. */
	if (failed == 0)
		warn_undefined_static(ctx);

	/* Each alias becomes a module symbol that is another name of its target. */
	if (failed == 0)
		resolve_aliases(ctx, 1);

	/* The symbols get the visibility the declarations named, and definitions that name none the one the options chose. */
	if (failed == 0)
		apply_default_visibility(ctx);

	/* Reports whether the unit was completed. */
	if (failed != 0)
		return -1;

	/* Succeeded: the unit is complete. */
	return 0;
}

/*
 * Finds the target of every alias among the definitions of the unit: 0, or
 * -1 after a diagnostic.  The first pass (bind 0) checks the targets and
 * marks each one used, so a static target is generated; the second (bind 1)
 * names the target in the alias's module symbol.
 */
static int
resolve_aliases(
	struct fe_ctx *ctx,
	int bind)
{
	struct fe_symbol *entity;
	struct fe_symbol *target;
	struct fe_symbol *candidate;
	struct ir_symbol *alias_symbol;
	const char *candidate_name;
	size_t index;
	size_t other;
	uint32_t number;
	int failed;

	failed = 0;
	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->attrs.alias == NULL)
			continue;

		/* An alias defines nothing of its own, so a definition of its name, a tentative one included, is an error. */
		if (entity->function != NULL || entity->defined != 0 || entity->tentative != 0) {
			zc_error(ctx->diag, &entity->loc, "'%s' is defined and is also an alias", entity->name);
			failed = 1;
			continue;
		}

		/* The target is a function or object of the same kind that this unit defines. */
		target = NULL;
		for (other = 0;
		     other < ctx->file_symbols.count;
		     other++) {
			candidate = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, other);
			candidate_name = candidate->name;
			if (candidate->asm_name != NULL)
				candidate_name = candidate->asm_name;

			if (strcmp(candidate_name, entity->attrs.alias) != 0 || candidate->kind != entity->kind)
				continue;

			if (candidate->attrs.alias != NULL)
				continue;

			if (candidate->function != NULL || candidate->defined != 0 || candidate->tentative != 0)
				target = candidate;
		}

		if (target == NULL) {
			zc_error(ctx->diag, &entity->loc, "'%s' is an alias of '%s', which this translation unit does not define", entity->name, entity->attrs.alias);
			failed = 1;
			continue;
		}

		/* The first pass keeps the target. */
		if (bind == 0) {
			target->used = 1;
			target->is_root = 1;
			continue;
		}

		/* The second names it in the module symbol of the alias. */
		fe_irgen_symbol(ctx, target);
		number = fe_irgen_symbol(ctx, entity);
		alias_symbol = ir_symbol_at(ctx->module, number);
		alias_symbol->alias = ir_symbol_at(ctx->module, target->ir_symbol - 1)->name;
		alias_symbol->discardable = 0;
	}

	if (failed != 0)
		return -1;

	/* Succeeded: every alias has its target. */
	return 0;
}

/*
 * Gives each module symbol the visibility its declarations named, then the
 * default visibility of the options to each definition with external linkage
 * whose declarations name no visibility.
 *
 * A declaration after the symbol was made (a later redeclaration, or one
 * under #pragma GCC visibility) may name the visibility, so it is copied here
 * once more for every name.
 *
 * A definition is a function with a body, an object with a definition (a
 * tentative one included) and an alias, as with GCC's -fvisibility.  A name
 * the unit only refers to keeps the default visibility, so a reference to
 * another module's symbol still binds to it.
 */
static void
apply_default_visibility(
	struct fe_ctx *ctx)
{
	struct fe_symbol *entity;
	struct ir_symbol *target;
	size_t index;

	/* Copies the visibility a declaration named to the symbol of the name. */
	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->kind != FE_SYM_FUNCTION && entity->kind != FE_SYM_OBJECT)
			continue;

		/* Only a name that was given a visibility and reached the module has one to copy. */
		if (entity->attrs.has_visibility == 0 || entity->ir_symbol == 0)
			continue;

		target = ir_symbol_at(ctx->module, entity->ir_symbol - 1);
		target->visibility = entity->attrs.visibility;
	}

	/* The default visibility changes nothing. */
	if (ctx->options->default_visibility == ZC_STV_DEFAULT)
		return;

	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->kind != FE_SYM_FUNCTION && entity->kind != FE_SYM_OBJECT)
			continue;

		/* Only a name other modules could bind to, with no visibility of its own. */
		if (entity->linkage != FE_LINK_EXTERNAL || entity->attrs.has_visibility != 0 || entity->ir_symbol == 0)
			continue;

		/* Only what the module defines. */
		target = ir_symbol_at(ctx->module, entity->ir_symbol - 1);
		if (target->defined == 0 && target->alias == NULL)
			continue;

		target->visibility = ctx->options->default_visibility;
	}
}

/*
 * Checks that no two entities of the unit have the same symbol name.
 *
 * An asm label can give two identifiers one name, or give an identifier the
 * name of another.  Declarations that agree on being a function or an object
 * and that define it at most once share the one symbol, as extern
 * declarations do; any other pair is an error.  Returns 0, or -1 after a
 * diagnostic.
 */
static int
check_symbol_names(
	struct fe_ctx *ctx)
{
	struct zc_hash names;
	struct fe_symbol *entity;
	struct fe_symbol *owner;
	const char *symbol_name;
	size_t index;
	int defines_entity;
	int defines_owner;
	int failed;

	/* Each entity is looked up by the name its symbol gets. */
	zc_hash_init(&names);
	failed = 0;
	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->kind != FE_SYM_FUNCTION && entity->kind != FE_SYM_OBJECT)
			continue;

		symbol_name = entity->name;
		if (entity->asm_name != NULL)
			symbol_name = entity->asm_name;

		owner = zc_hash_get(&names, symbol_name, strlen(symbol_name));
		if (owner == NULL) {
			zc_hash_put(&names, symbol_name, strlen(symbol_name), entity);
			continue;
		}

		/* What an entity defines: a function with a body, an object with a definition or a tentative one. */
		defines_entity = entity->defined != 0 || entity->tentative != 0 || entity->function != NULL;
		defines_owner = owner->defined != 0 || owner->tentative != 0 || owner->function != NULL;
		if (entity->kind == owner->kind && (defines_entity == 0 || defines_owner == 0))
			continue;

		zc_error(ctx->diag, &entity->loc, "'%s' and '%s' have the same symbol name '%s'", entity->name, owner->name, symbol_name);
		zc_note(ctx->diag, &owner->loc, "'%s' was declared here", owner->name);
		failed = 1;
	}

	zc_hash_free(&names);

	/* Reports whether the names are distinct. */
	if (failed != 0)
		return -1;

	/* Succeeded: no name is shared in a way that is wrong. */
	return 0;
}

/*
 * Defines an object that only a tentative definition defines (C90 6.7.2).
 *
 * Its type is the one the declarations agreed on.  An array whose length no
 * declaration gave has one element, with a warning; an incomplete type with
 * internal linkage is an error, because no later declaration of that
 * identifier can complete a name nothing else can see.  Returns 0, or -1 after
 * a diagnostic.
 */
static int
finish_object(
	struct fe_ctx *ctx,
	struct fe_symbol *entity)
{
	const struct fe_type *type;
	unsigned long errors_before;
	int complete;
	int status;

	/* An object with a definition, or with only extern declarations, is not tentative. */
	if (entity->tentative == 0 || entity->defined != 0)
		return 0;

	/* An incomplete type needs a decision before the object has a size. */
	type = entity->type;
	complete = fe_type_is_complete(type);
	if (complete == 0) {
		if (entity->linkage == FE_LINK_INTERNAL) {
			zc_error(ctx->diag, &entity->loc, "tentative definition of '%s' has internal linkage and an incomplete type", entity->name);
			return -1;
		}

		/* An array of unknown length has the one element the end of the unit gives it. */
		if (type->kind == FE_TY_ARRAY) {
			zc_warning(ctx->diag, &entity->loc, "array '%s' assumed to have one element", entity->name);
			entity->type = fe_type_array(ctx, type->base, 1, 1);
		}
	}

	/* A mode without code generation checks the size and stops. */
	if (ctx->options->no_codegen != 0) {
		errors_before = ctx->diag->error_count;
		fe_type_size(ctx, entity->type, &entity->loc);
		if (ctx->diag->error_count != errors_before)
			return -1;

		return 0;
	}

	/* The object is zero filled; an incomplete type that is left is reported by its size. */
	status = fe_irgen_object(ctx, entity, NULL);
	if (status != 0)
		return -1;

	/* Succeeded: the tentative definition is a definition. */
	return 0;
}

/*
 * Makes the object that lists a constructor or a destructor for the loader.
 *
 * The object holds the address of the function and sits in .init_array (or
 * .fini_array); a priority adds its five-digit number to the section's name,
 * the constructor's or the destructor's (a function may be both, each with
 * a priority of its own), and 0 is a priority like any other.  The priority
 * 65535 is the default one, which adds no number.
 * Nothing refers to the object, so it is kept.
 */
static void
emit_init_entry(
	struct fe_ctx *ctx,
	const struct fe_symbol *entity,
	int is_destructor)
{
	struct ir_symbol *object;
	struct ir_data *data;
	struct zc_buf text;
	unsigned size;
	unsigned priority;
	uint32_t number;
	int has_priority;

	/* Names the object after the next free number of the unit's statics. */
	zc_buf_init(&text);
	zc_buf_printf(&text, ".initfn.%lu", ctx->static_count);
	ctx->static_count++;
	number = ir_symbol_get(ctx->module, (const char *)text.data, IR_SYM_OBJECT);

	/* The object is one pointer holding the address of the function. */
	size = ctx->target->size[ZC_CT_POINTER];
	data = ir_data_new(ctx->module, number, size, size);
	zc_buf_zero(&data->bytes, size);
	ir_data_add_reloc(ctx->module, data, 0, entity->ir_symbol - 1, 0);

	/* The section is the list the loader reads, ordered by the priority when there is one. */
	zc_buf_reset(&text);
	if (is_destructor != 0)
		zc_buf_puts(&text, ".fini_array");
	else
		zc_buf_puts(&text, ".init_array");

	has_priority = 0;
	priority = 0;
	if (is_destructor != 0 && entity->attrs.has_destructor_priority != 0) {
		has_priority = 1;
		priority = entity->attrs.destructor_priority;
	} else if (is_destructor == 0 && entity->attrs.has_constructor_priority != 0) {
		has_priority = 1;
		priority = entity->attrs.constructor_priority;
	}

	/* The default priority, 65535, is the list without a number, where GCC puts it too. */
	if (has_priority != 0 && priority != FE_INIT_PRIORITY_DEFAULT)
		zc_buf_printf(&text, ".%05u", priority);

	object = ir_symbol_at(ctx->module, number);
	object->linkage = IR_LINK_INTERNAL;
	object->keep = 1;
	object->discardable = 0;
	object->section = pp_intern(ctx->pp, (const char *)text.data, text.length);
	zc_buf_free(&text);
}

/*
 * Generates the IR of the functions the unit defines and keeps.
 *
 * A function with internal linkage that nothing refers to is left out, which
 * keeps unused static and static inline functions from costing code.  A
 * function that is inline in the sense of C90 and has external linkage means
 * different things to different compilers, so it is refused.  In C99 and C17
 * an inline definition of an external function is not generated (its calls
 * refer to the external definition, C99 6.7.4p7), and a function that has an
 * external declaration too is an ordinary external definition.  A static
 * inline function is marked discardable, so the linker drops it when no other
 * part of the program refers to it.
 */
static int
emit_functions(
	struct fe_ctx *ctx)
{
	struct fe_symbol *entity;
	struct ir_symbol *target;
	size_t index;
	int is_inline;
	int failed;
	int status;

	/* Finds the static functions that something reaches. */
	mark_reached(ctx);

	/* Visits the functions in the order the unit declared them. */
	failed = 0;
	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->kind != FE_SYM_FUNCTION || entity->function == NULL)
			continue;

		/* The definition may be the one that said inline. */
		is_inline = entity->is_inline;
		if (entity->function->symbol != NULL && entity->function->symbol->is_inline != 0)
			is_inline = 1;

		/* C90 has no meaning of inline for an external function that every compiler shares. */
		if (ctx->options->standard == FE_STD_C89 &&
		    is_inline != 0 &&
		    entity->linkage == FE_LINK_EXTERNAL) {
			zc_error(ctx->diag, &entity->loc, "non-static inline function '%s' is not supported", entity->name);
			failed = 1;
			continue;
		}

		/*
		 * gnu_inline turns the C99 rule around: extern inline gives no
		 * definition and inline alone gives one.  Nothing here follows
		 * that rule, and the C99 one would define or leave out the
		 * wrong functions.
		 */
		if (is_inline != 0 &&
		    entity->attrs.gnu_inline != 0 &&
		    entity->linkage == FE_LINK_EXTERNAL) {
			zc_error(ctx->diag, &entity->loc, "attribute 'gnu_inline' is not supported on '%s', which is not static", entity->name);
			failed = 1;
			continue;
		}

		/* An inline definition provides no external definition; calls go to the definition of another unit (C99 6.7.4p7). */
		if (ctx->options->standard != FE_STD_C89 &&
		    is_inline != 0 &&
		    entity->linkage == FE_LINK_EXTERNAL &&
		    entity->inline_external == 0)
			continue;

		/* A function that only this unit can call and nothing calls is not generated. */
		if (entity->linkage == FE_LINK_INTERNAL &&
		    entity->used == 0 &&
		    entity->attrs.used == 0 &&
		    entity->attrs.constructor == 0 &&
		    entity->attrs.destructor == 0)
			continue;

		/* A static function that is reached cannot be made without the floating-point registers, and neither can an external one that a declaration after its definition asks it of; no call in the unit leads to the others. */
		if (entity->is_reached != 0)
			fe_builtin_refuse_target(ctx, &entity->attrs.target, entity->function->symbol);

		/* Generates the whole function. */
		status = fe_irgen_function(ctx, entity, entity->function);
		if (status != 0) {
			failed = 1;
			continue;
		}

		/* The module put the names of the runtime's functions in as discardable; a function the unit defines is not, unless it is static inline. */
		target = ir_symbol_at(ctx->module, entity->ir_symbol - 1);
		target->discardable = 0;
		if (is_inline != 0 && entity->linkage == FE_LINK_INTERNAL)
			target->discardable = 1;

		/* A constructor or a destructor is listed where the loader finds the functions to run. */
		if (entity->attrs.constructor != 0)
			emit_init_entry(ctx, entity, 0);

		if (entity->attrs.destructor != 0)
			emit_init_entry(ctx, entity, 1);
	}

	/* Reports whether every function was generated. */
	if (failed != 0)
		return -1;

	/* Succeeded: the functions are in the module. */
	return 0;
}

/*
 * Marks the functions of the unit that may run: is_reached of each.
 *
 * They are the external ones, the ones an attribute or something outside
 * every function keeps, and all that the body of one of them refers to.
 */
static void
mark_reached(
	struct fe_ctx *ctx)
{
	struct zc_vec reached;
	struct fe_symbol *entity;
	struct fe_symbol **slot;
	struct fe_reference *reference;
	size_t index;

	/* Starts with the functions that need no other to be reached. */
	zc_vec_init(&reached, sizeof(struct fe_symbol *));
	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->kind != FE_SYM_FUNCTION || entity->function == NULL)
			continue;

		if (entity->linkage == FE_LINK_INTERNAL &&
		    entity->is_root == 0 &&
		    entity->attrs.used == 0 &&
		    entity->attrs.constructor == 0 &&
		    entity->attrs.destructor == 0)
			continue;

		entity->is_reached = 1;
		slot = zc_vec_push(&reached);
		*slot = entity;
	}

	/* Follows the references of each one, which add more at the end. */
	for (index = 0;
	     index < reached.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&reached, index);
		for (reference = entity->function->references;
		     reference != NULL;
		     reference = reference->next) {
			if (reference->entity->is_reached != 0 || reference->entity->function == NULL)
				continue;

			reference->entity->is_reached = 1;
			slot = zc_vec_push(&reached);
			*slot = reference->entity;
		}
	}

	zc_vec_free(&reached);
}

/*
 * Warns about the static functions that the code of the unit refers to and
 * that have no definition.
 *
 * No other unit can define one, so the link would fail.  Only a reference
 * that was generated counts: an operand that is not evaluated and a function
 * that is not kept need no definition.
 *
 * Procedure referenced: [C17] 6.9p3 (an identifier with internal linkage that
 * is used in an expression shall have exactly one external definition in the
 * unit, unless it is the operand of sizeof or _Alignof).
 */
static void
warn_undefined_static(
	struct fe_ctx *ctx)
{
	const struct fe_symbol *entity;
	size_t index;

	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->kind != FE_SYM_FUNCTION || entity->linkage != FE_LINK_INTERNAL)
			continue;

		/* A body or an alias defines it. */
		if (entity->function != NULL || entity->defined != 0 || entity->attrs.alias != NULL)
			continue;

		/* A reference gave it its module symbol. */
		if (entity->ir_symbol != 0)
			zc_warning(ctx->diag, &entity->loc, "'%s' is declared static and used, but never defined", entity->name);
	}
}

/* Warns about unused static functions and objects under -Wall. */
static void
warn_unused(
	struct fe_ctx *ctx)
{
	struct fe_symbol *entity;
	size_t index;
	int is_defined;

	/* Only -Wall asks for these warnings. */
	if (ctx->options->warn_all == 0)
		return;

	/* A header's static names are for the units that include it. */
	if (ctx->options->header != 0)
		return;

	/* A name only this unit can use, and that nothing uses, is dead. */
	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->linkage != FE_LINK_INTERNAL)
			continue;

		if (entity->used != 0 || entity->attrs.used != 0)
			continue;

		/* A constructor or a destructor is run by the loader. */
		if (entity->attrs.constructor != 0 || entity->attrs.destructor != 0)
			continue;

		/* A name marked maybe_unused is meant to stay unused (C23 6.7.13.4). */
		if (entity->attrs.maybe_unused != 0)
			continue;

		/* A name declared in an included file is the header's business, not the unit's. */
		if (ctx->main_file == NULL || entity->loc.file != ctx->main_file)
			continue;

		/* A function is dead when it has a body; a static inline one is meant to be dropped, so it is not warned about. */
		if (entity->kind == FE_SYM_FUNCTION) {
			if (entity->function == NULL || entity->is_inline != 0)
				continue;

			zc_warning(ctx->diag, &entity->loc, "'%s' defined but not used", entity->name);
			continue;
		}

		/* An object is dead when it is defined here. */
		is_defined = 0;
		if (entity->defined != 0 || entity->tentative != 0)
			is_defined = 1;

		if (entity->kind == FE_SYM_OBJECT && is_defined != 0)
			zc_warning(ctx->diag, &entity->loc, "'%s' defined but not used", entity->name);
	}
}

/*
 * Opens one nesting level at the current token: 0, or -1 after a diagnostic
 * when FE_NESTING_MAX levels are open, with the rest of the construct skipped.
 */
int
fe_nest_enter(
	struct fe_ctx *ctx,
	const char *what)
{
	const struct fe_token *token;

	/* A level within the limit is counted. */
	if (ctx->nesting < FE_NESTING_MAX) {
		ctx->nesting++;
		return 0;
	}

	/* Too deep: diagnoses it at the current token and skips what the construct would read, so the levels around it do not repeat the error. */
	token = fe_peek(&ctx->lexer, 0);
	zc_error(ctx->diag, &token->loc, "%s is nested too deeply (the limit is %u levels)", what, (unsigned)FE_NESTING_MAX);
	skip_nested(ctx);
	return -1;
}

/*
 * Opens one nesting level at loc: 0, or -1 after a diagnostic when FE_NESTING_MAX levels are open.
 */
int
fe_nest_enter_at(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *what)
{
	/* A level within the limit is counted. */
	if (ctx->nesting < FE_NESTING_MAX) {
		ctx->nesting++;
		return 0;
	}

	/* Too deep: diagnoses it at loc; the tree is already read, so no token is skipped. */
	zc_error(ctx->diag, loc, "%s is nested too deeply (the limit is %u levels)", what, (unsigned)FE_NESTING_MAX);
	return -1;
}

/*
 * Closes one nesting level.
 */
void
fe_nest_leave(
	struct fe_ctx *ctx)
{
	/* A leave with nothing open is the front end's own mistake. */
	if (ctx->nesting == 0)
		zc_internal_error(__FILE__, __LINE__, "nesting count is 0 at a leave");
	ctx->nesting--;
}

/*
 * Skips tokens up to a closer or a semicolon that the nested construct would not have read itself, so the callers can go on reading.
 */
static void
skip_nested(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned long depth;

	/* Reads tokens, keeping the brackets balanced. */
	depth = 0;
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;
		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_LPAREN ||
			    token->punct == FE_P_LBRACKET ||
			    token->punct == FE_P_LBRACE) {
				depth++;
			} else if (token->punct == FE_P_RPAREN ||
			           token->punct == FE_P_RBRACKET ||
			           token->punct == FE_P_RBRACE) {
				/* A closer of an outer level is left for the outer construct. */
				if (depth == 0)
					return;
				depth--;
			} else if (token->punct == FE_P_SEMICOLON && depth == 0) {
				return;
			}
		}

		/* A pragma is claimed by fe_skip_token, which fe_advance would diagnose. */
		fe_skip_token(&ctx->lexer);
	}
}
