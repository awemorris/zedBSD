/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Symbol resolution: strong definitions over weak over common, the first of
 * equals kept, COMDAT groups kept once, archive members pulled for strong
 * undefined references, those of shared objects too, until nothing more is
 * pulled, common symbols allocated, the linker's own symbols defined when
 * referenced, and the undefined and export checks after the relocation scan.
 *
 * The archives named before a shared object are searched before that object's
 * symbols are added, so that of an archive and a shared object that define a
 * name, the one named first gives it.  Every archive is searched once more when
 * every input has been read.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fnmatch.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "ld/ld_script.h"

/*
 * The names of the symbols the linker defines when an input refers to them
 * and no input defines them, in the order they are looked up.  "__start_X"
 * and "__stop_X" are not here: their names depend on the sections present.
 *
 * Values referenced: design of the linker, section "linker defined symbols"; the names
 * are those the C run-time start-up code and the libc refer to.
 */
static const char *const lk_synthetic_names[] = {
	"_GLOBAL_OFFSET_TABLE_",
	".TOC.",
	"_DYNAMIC",
	"__ehdr_start",
	"__dso_handle",
	"__preinit_array_start",
	"__preinit_array_end",
	"__init_array_start",
	"__init_array_end",
	"__fini_array_start",
	"__fini_array_end",
	"_etext",
	"etext",
	"__etext",
	"_edata",
	"edata",
	"__bss_start",
	"_end",
	"end"
};

/*
 * The names the run-time loader itself gives to every program, so that no
 * input of the link has to define them.
 *
 * Values referenced: the function that the general-dynamic code sequences of
 * the thread-local storage ABI call, and its i386 form with three
 * underscores; the loader of this system (src/rtld) answers both itself.
 */
static const char *const lk_loader_names[] = {
	"__tls_get_addr",
	"___tls_get_addr"
};

static struct lk_symbol *symbol_get(struct lk_ctx *ctx, const char *name);
static const char *wrapped_reference_name(struct lk_ctx *ctx, const char *name);
static struct lk_symbol *symbol_local(struct lk_ctx *ctx, struct lk_file *file, uint32_t index);
static int merge_definition(struct lk_ctx *ctx, struct lk_symbol *symbol, struct lk_file *file, uint32_t index, const struct zc_obj_symbol *entry);
static void merge_reference(struct lk_symbol *symbol, struct lk_file *file, uint32_t index, const struct zc_obj_symbol *entry);
static void reference_option_names(struct lk_ctx *ctx);
static void reference_script_names(struct lk_ctx *ctx);
static void settle_dropped(struct lk_ctx *ctx);
static void merge_visibility(struct lk_symbol *symbol, unsigned visibility);
static int apply_comdat(struct lk_ctx *ctx, struct lk_file *file);
static const char *group_signature(const struct lk_file *file, uint32_t index);
static int add_shared_symbols(struct lk_ctx *ctx, struct lk_file *file);
static void allocate_commons(struct lk_ctx *ctx);
static int check_undefined(struct lk_ctx *ctx);
static int check_shared_hidden_references(struct lk_ctx *ctx);
static int needed_shared_defines(const struct lk_ctx *ctx, const struct lk_symbol *symbol);
static int is_loader_name(const char *name);
static void report_undefined(struct lk_ctx *ctx, const struct lk_symbol *symbol);
static int check_entry(struct lk_ctx *ctx);
static void define_synthetic(struct lk_ctx *ctx, const char *name, const struct zc_hash *alloc_sections);
static void define_script_got_symbol(struct lk_ctx *ctx);
static void index_alloc_sections(const struct lk_ctx *ctx, struct zc_hash *alloc_sections);
static int is_c_identifier(const char *name);
static struct lk_symbol *symbol_new(struct lk_ctx *ctx, const char *name);
static unsigned visibility_rank(unsigned visibility);
static void take_definition(struct lk_symbol *symbol, struct lk_file *file, uint32_t index, const struct zc_obj_symbol *entry);
static void take_common(struct lk_symbol *symbol, struct lk_file *file, uint32_t index, const struct zc_obj_symbol *entry);
static int member_is_needed(const struct lk_ctx *ctx, const struct lk_archive *archive, size_t member);
static void mark_dynamic_needs(struct lk_ctx *ctx);
static int export_list_matches(const struct lk_ctx *ctx, const char *name);
static int export_list_read(struct lk_ctx *ctx, const char *path);

/*
 * Adds one file's symbols to the table by the resolution rules: strong over weak over common, the first of equals kept, duplicates of strong definitions an error; COMDAT groups already kept are discarded.
 */
int
lk_symbols_add_file(
	struct lk_ctx *ctx,
	struct lk_file *file)
{
	struct zc_obj_symbol entry_copy;
	const struct zc_obj_symbol *entry;
	struct lk_symbol *symbol;
	const char *resolved_name;
	unsigned long errors_before;
	uint32_t count;
	uint32_t index;
	int status;
	int discarded;

	/* A shared object contributes its dynamic symbols only. */
	errors_before = ctx->diag->error_count;
	if (file->kind == LK_FILE_SHARED) {
		status = add_shared_symbols(ctx, file);
		if (status != 0)
			return -1;

		/* Succeeded: the shared object's symbols are in the table. */
		return 0;
	}

	/* An object may bring new references, so the archives have to be searched again. */
	ctx->archives_searched = 0;

	/* Discards the members of COMDAT groups an earlier file kept, before their symbols are read. */
	status = apply_comdat(ctx, file);
	if (status != 0)
		return -1;

	/* Adds the symbols in the object's order, after the null symbol. */
	count = (uint32_t)file->object->symbols.count;
	for (index = 1; index < count; index++) {
		entry = zc_obj_symbol_at(file->object, index);

		/* A local symbol is private to its file and never in the name table. */
		if (entry->binding == ZC_STB_LOCAL) {
			file->symbols[index] = symbol_local(ctx, file, index);
			continue;
		}

		/* Only global and weak symbols take part in resolution. */
		if (entry->binding != ZC_STB_GLOBAL && entry->binding != ZC_STB_WEAK) {
			zc_error(ctx->diag, NULL, "%s: symbol `%s' has an unsupported binding %lu", file->name, entry->name, (unsigned long)entry->binding);
			continue;
		}

		/* An indirect function needs a relocation the run-time loader does not have. */
		if (entry->type == ZC_STT_LOOS) {
			zc_error(ctx->diag, NULL, "%s: unsupported symbol type IFUNC: `%s'", file->name, entry->name);
			continue;
		}

		/* A common symbol must have a section index in the reader's form; a defined one must name a section of its object. */
		if (entry->section != ZC_OBJ_UNDEF && entry->section != ZC_OBJ_ABS && entry->section != ZC_OBJ_COMMON && entry->section >= file->object->sections.count) {
			zc_error(ctx->diag, NULL, "%s: symbol `%s' is in a section that does not exist", file->name, entry->name);
			continue;
		}

		/* Undefined references to a wrapped symbol or its __real_ counterpart are redirected; definitions keep their own name. */
		resolved_name = entry->name;
		if (entry->section == ZC_OBJ_UNDEF)
			resolved_name = wrapped_reference_name(ctx, entry->name);

		/* The name's one shared record, and the visibility every file's use of the name asks for. */
		symbol = symbol_get(ctx, resolved_name);
		file->symbols[index] = symbol;
		merge_visibility(symbol, entry->visibility);

		/* An undefined symbol is a reference. */
		if (entry->section == ZC_OBJ_UNDEF) {
			merge_reference(symbol, file, index, entry);
			continue;
		}

		/* A symbol defined in a section a COMDAT group discarded is not a definition: the kept group defines it. */
		discarded = 0;
		if (entry->section != ZC_OBJ_ABS && entry->section != ZC_OBJ_COMMON)
			discarded = file->sections[entry->section].discarded;
		if (discarded != 0) {
			entry_copy = *entry;
			entry_copy.binding = ZC_STB_WEAK;
			entry_copy.section = ZC_OBJ_UNDEF;
			merge_reference(symbol, file, index, &entry_copy);

			/* When the kept group turns out not to, the file's own uses of a strong name have no definition. */
			if (entry->binding == ZC_STB_GLOBAL)
				symbol->dropped_strongly = 1;
			continue;
		}

		/* A definition is merged by the rules of strong, weak and common. */
		merge_definition(ctx, symbol, file, index, entry);
	}

	/* Reports whether this file added an error (a duplicate definition, for one). */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the file's symbols are in the table. */
	return 0;
}

/*
 * Loads the archive members that are still wanted when every input has been read, and settles the names whose definitions went with dropped groups.
 */
int
lk_resolve_archives(
	struct lk_ctx *ctx)
{
	int status;

	/* Searches all the archives as one group, for the names that are still wanted. */
	status = lk_search_archives(ctx);

	/* No further definition can come now. */
	settle_dropped(ctx);

	/* Reports a duplicate or damage found while loading members. */
	if (status != 0)
		return -1;

	/* Succeeded: no member defines a name that is still strongly referenced and undefined. */
	return 0;
}

/*
 * Loads, from the archives read so far, the members that define a strongly referenced undefined symbol, or one that a shared input wants, again and again until none is loaded (every archive is one group).
 */
int
lk_search_archives(
	struct lk_ctx *ctx)
{
	struct lk_archive *archive;
	struct lk_archive_member *entry;
	size_t archive_index;
	size_t member;
	int loaded;
	int again;
	int needed;
	int status;
	int failed;

	/* Nothing was added since the last search, so the archives have nothing more to give. */
	if (ctx->archives_searched != 0)
		return 0;

	/* The names the command line references are wanted from the first search on. */
	reference_option_names(ctx);

	/* Passes over every archive in command order until a pass loads nothing: a loaded member can refer to a member of an archive before its own. */
	failed = 0;
	do {
		loaded = 0;
		for (archive_index = 0; archive_index < ctx->archives.count; archive_index++) {
			archive = *(struct lk_archive **)zc_vec_at(&ctx->archives, archive_index);

			/* Searches one archive until it gives nothing more, so that what its members ask for comes from it before a later archive. */
			do {
				again = 0;

				/* Members are looked at in archive order, so the order they are loaded in is fixed. */
				for (member = 0; member < archive->member_count; member++) {
					entry = &archive->members[member];
					if (entry->loaded != 0 || entry->object == NULL)
						continue;

					/* Loads the member that defines a name some file needs. */
					needed = member_is_needed(ctx, archive, member);
					if (needed == 0)
						continue;
					status = lk_load_archive_member(ctx, archive, member);
					if (status != 0)
						failed = 1;
					loaded = 1;
					again = 1;
				}
			} while (again != 0);
		}
	} while (loaded != 0);

	/* Until an object or an archive is added, another search would take nothing. */
	ctx->archives_searched = 1;

	/* Reports a duplicate or damage found while loading members. */
	if (failed != 0)
		return -1;

	/* Succeeded: no member of an archive read so far defines a name that is wanted. */
	return 0;
}

/*
 * Allocates COMMON symbols, defines the linker's symbols that are referenced, and checks the entry symbol.
 */
int
lk_symbols_finish(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;
	struct zc_hash alloc_sections;
	unsigned long errors_before;
	size_t index;
	int alloc_indexed;
	int status;

	/* The names a linker script assigns are made first, so that an assigned name takes no place among the common symbols. */
	errors_before = ctx->diag->error_count;
	if (ctx->script != NULL) {
		status = lk_script_define_symbols(ctx);
		if (status != 0)
			return -1;
	}

	/* Gives the common symbols their places in the synthetic .bss. */
	allocate_commons(ctx);

	/* Defines the linker's own symbols that an input refers to and none defines; a linker script names them itself, and only the global offset table is still the linker's. */
	if (ctx->script == NULL) {
		for (index = 0; index < ZC_COUNTOF(lk_synthetic_names); index++)
			define_synthetic(ctx, lk_synthetic_names[index], NULL);
	} else {
		define_script_got_symbol(ctx);
	}

	/* The names "__start_X" and "__stop_X" depend on the sections the inputs bring; index them once if needed. */
	alloc_indexed = 0;
	zc_hash_init(&alloc_sections);
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state != LK_SYM_UNDEFINED && symbol->state != LK_SYM_SHARED)
			continue;
		if (strncmp(symbol->name, LK_START_PREFIX, strlen(LK_START_PREFIX)) == 0 ||
		    strncmp(symbol->name, LK_STOP_PREFIX, strlen(LK_STOP_PREFIX)) == 0) {
			if (alloc_indexed == 0) {
				index_alloc_sections(ctx, &alloc_sections);
				alloc_indexed = 1;
			}
			define_synthetic(ctx, symbol->name, &alloc_sections);
		}
	}
	zc_hash_free(&alloc_sections);

	/* An executable needs its entry point. */
	status = check_entry(ctx);
	if (status != 0)
		return -1;

	/* Reports an error found while allocating (a common symbol too large). */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: every referenced linker symbol is defined and the commons have places. */
	return 0;
}

/*
 * Decides which shared objects the output needs, and the binding of the names it imports from them.
 */
void
lk_symbols_settle_needed(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;
	size_t index;

	/*
	 * A definition in a shared object does not reach a name that is not visible outside this output.  The name is then
	 * undefined: 0 with weak references only, and an error when a relocation needs it otherwise.
	 */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state != LK_SYM_SHARED || symbol->visibility == ZC_STV_DEFAULT)
			continue;
		symbol->state = LK_SYM_UNDEFINED;
		symbol->binding = ZC_STB_WEAK;
		if (symbol->referenced_strongly != 0)
			symbol->binding = ZC_STB_GLOBAL;
		symbol->value = 0;
		symbol->size = 0;
	}

	/* A shared object is needed when it defines a name that some object refers to with a reference that is not weak. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state == LK_SYM_SHARED && symbol->referenced_strongly != 0)
			symbol->file->needed = 1;
	}

	/*
	 * An import has the binding of the references to it, whatever the shared object calls its definition: the program
	 * starts without a name it only refers to weakly, and does not start without the others.  A name of a shared object
	 * that is not needed has weak references only, and stays an import, for the program may still load the object.
	 */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state != LK_SYM_SHARED)
			continue;
		symbol->binding = ZC_STB_WEAK;
		if (symbol->referenced_strongly != 0)
			symbol->binding = ZC_STB_GLOBAL;
	}
}

/*
 * Reports undefined symbols that are strongly referenced by a relocation the scan kept, and decides which symbols the dynamic symbol table needs.
 */
int
lk_symbols_check_undefined(
	struct lk_ctx *ctx)
{
	int status;

	/* Reports the symbols no input defines. */
	status = check_undefined(ctx);
	if (status != 0)
		return -1;

	/* Reports hidden definitions of an executable that a needed shared object references. */
	status = check_shared_hidden_references(ctx);
	if (status != 0)
		return -1;

	/* Marks the symbols that must be in .dynsym (imports and exports). */
	mark_dynamic_needs(ctx);

	/* Succeeded: no unresolved symbol remains that the output needs. */
	return 0;
}

/*
 * Tells whether a definition goes into the output's dynamic symbol table: 1
 * or 0.
 */
int
lk_symbol_is_exported(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	int listed;

	/* A static executable has no dynamic symbol table. */
	if (ctx->options->kind == LK_OUTPUT_EXEC)
		return 0;

	/* Only a definition other modules can see. */
	if (symbol->state != LK_SYM_DEFINED && symbol->state != LK_SYM_COMMON)
		return 0;
	if (symbol->visibility != ZC_STV_DEFAULT && symbol->visibility != ZC_STV_PROTECTED)
		return 0;

	/* A name the version script made local is not exported. */
	if (symbol->version_local != 0)
		return 0;

	/* A shared object exports all of them. */
	if (ctx->options->kind == LK_OUTPUT_SHARED)
		return 1;

	/* An executable exports all of them under -E, the names a shared object also has (it finds the executable's definition first) and the names the export lists have. */
	if (ctx->options->export_dynamic != 0)
		return 1;
	if (symbol->referenced_by_shared != 0)
		return 1;
	listed = export_list_matches(ctx, symbol->name);
	return listed;
}

/*
 * Returns the global symbol named name, or NULL.
 */
struct lk_symbol *
lk_symbol_lookup(
	const struct lk_ctx *ctx,
	const char *name)
{
	struct lk_symbol *symbol;

	/* The table holds the globals by name. */
	symbol = zc_hash_get(&ctx->symbol_table, name, strlen(name));

	/* The symbol, or NULL when no input mentions the name. */
	return symbol;
}

/*
 * Returns the name of the entry symbol: the -e name, else the linker
 * script's ENTRY, else the default of the options (which may be NULL).
 */
const char *
lk_entry_name(
	const struct lk_ctx *ctx)
{
	/* The command line wins over the script. */
	if (ctx->options->entry_given != 0)
		return ctx->options->entry;

	/* The script wins over the default. */
	if (ctx->script != NULL) {
		if (ctx->script->entry != NULL)
			return ctx->script->entry;
	}

	/* The default, or NULL. */
	return ctx->options->entry;
}

/*
 * Records a non-weak undefined reference that no file makes.
 */
void
lk_symbol_reference(
	struct lk_ctx *ctx,
	const char *name)
{
	struct lk_symbol *symbol;

	/* The name is referenced as by an object, and an object that mentions it later is the one an error names. */
	symbol = symbol_get(ctx, name);
	symbol->referenced_strongly = 1;
	if (symbol->state == LK_SYM_UNDEFINED)
		symbol->binding = ZC_STB_GLOBAL;
}

/*
 * Makes name a symbol the linker script assigns: it wins over any definition
 * of the inputs.
 */
void
lk_symbol_set_script(
	struct lk_ctx *ctx,
	const char *name,
	int hidden)
{
	struct lk_symbol *symbol;

	/* The script's value replaces whatever the inputs give the name; the value itself comes with the layout. */
	symbol = symbol_get(ctx, name);
	symbol->state = LK_SYM_SYNTHETIC;
	symbol->script_defined = 1;
	symbol->section = NULL;
	symbol->synthetic_section = NULL;
	symbol->value = 0;
	symbol->size = 0;
	symbol->common_align = 0;
	symbol->type = ZC_STT_NOTYPE;
	symbol->binding = ZC_STB_GLOBAL;

	/* HIDDEN and PROVIDE_HIDDEN keep the name inside the output. */
	if (hidden != 0)
		merge_visibility(symbol, ZC_STV_HIDDEN);
}

/*
 * Shared output and default visibility and not -Bsymbolic.
 */
int
lk_symbol_is_preemptible(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	/* Only a shared object's symbols can be replaced by another module at run time. */
	if (ctx->options->kind != LK_OUTPUT_SHARED)
		return 0;

	/* A local symbol is not visible to other modules. */
	if (symbol->is_local != 0)
		return 0;

	/* The linker's own symbols are never replaced; only symbols this output defines can be. */
	if (symbol->state != LK_SYM_DEFINED && symbol->state != LK_SYM_COMMON)
		return 0;

	/* A hidden, internal or protected symbol binds here. */
	if (symbol->visibility != ZC_STV_DEFAULT)
		return 0;

	/* A name the version script keeps out of the dynamic symbol table cannot be replaced either. */
	if (symbol->version_local != 0)
		return 0;

	/* -Bsymbolic binds every symbol of the shared object to itself; -Bsymbolic-functions its functions; but a name an export list names stays replaceable. */
	if (ctx->options->symbolic != 0 && export_list_matches(ctx, symbol->name) == 0)
		return 0;
	if (ctx->options->symbolic_functions != 0 && symbol->type == ZC_STT_FUNC && export_list_matches(ctx, symbol->name) == 0)
		return 0;

	/* Another module may define the same name first. */
	return 1;
}

/*
 * Resolved at run time: shared definition, preemptible, or an undefined name the output leaves to the loader.
 */
int
lk_symbol_is_dynamic(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	int preemptible;

	/* A static executable has no run-time resolution at all. */
	if (ctx->options->kind == LK_OUTPUT_EXEC)
		return 0;

	/* A local symbol is resolved here. */
	if (symbol->is_local != 0)
		return 0;

	/* A name a shared object defines is found at run time. */
	if (symbol->state == LK_SYM_SHARED)
		return 1;

	/* A definition another module may replace is found at run time. */
	preemptible = lk_symbol_is_preemptible(ctx, symbol);
	if (preemptible != 0)
		return 1;

	/* Any other definition is bound when the output is linked. */
	if (symbol->state != LK_SYM_UNDEFINED)
		return 0;

	/* Another module's definition does not reach a name that is not visible outside this one, so it is resolved at link time (error when strong, 0 when weak). */
	if (symbol->visibility != ZC_STV_DEFAULT)
		return 0;

	/* An undefined name that is needed (strongly referenced) is found at run time. */
	if (symbol->referenced_strongly != 0)
		return 1;

	/* A shared object leaves any other weak name to the program that loads it. */
	if (ctx->options->kind == LK_OUTPUT_SHARED)
		return 1;

	/* An executable that only refers to it weakly may find it in an object of the running program when it is linked with a shared object; without one there is nothing to look in, and the name is 0. */
	if (ctx->has_shared == 0)
		return 0;

	/* A thread-local variable has no address that says it is missing, so the loader does not take a program that leaves one undefined. */
	if (symbol->type == ZC_STT_TLS)
		return 0;

	/* The loader looks the name up, and leaves 0 when no object defines it. */
	return 1;
}

/*
 * Defined in this output and bound here.
 */
int
lk_symbol_is_local_definition(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	int preemptible;

	/* Only what this output defines (a section's symbol, a common symbol, a linker symbol). */
	if (symbol->state != LK_SYM_DEFINED && symbol->state != LK_SYM_COMMON && symbol->state != LK_SYM_SYNTHETIC)
		return 0;

	/* A definition another module may replace is not bound here. */
	preemptible = lk_symbol_is_preemptible(ctx, symbol);
	if (preemptible != 0)
		return 0;

	/* The definition is in this output and nothing replaces it. */
	return 1;
}

/*
 * STT_FUNC.
 */
int
lk_symbol_is_function(
	const struct lk_symbol *symbol)
{
	/* A function symbol has the function type. */
	if (symbol->type == ZC_STT_FUNC)
		return 1;

	/* Any other type is not a function. */
	return 0;
}

/*
 * Tells whether a symbol is undefined with only weak references (it resolves to 0).
 */
int
lk_symbol_is_undefined_weak(
	const struct lk_symbol *symbol)
{
	/* A defined symbol is not undefined. */
	if (symbol->state != LK_SYM_UNDEFINED)
		return 0;

	/* One strong reference makes the missing definition an error rather than a 0. */
	if (symbol->referenced_strongly != 0)
		return 0;

	/* Only weak references name it. */
	return 1;
}

/* Table lookup or create UNDEFINED. */
static struct lk_symbol *
symbol_get(
	struct lk_ctx *ctx,
	const char *name)
{
	struct lk_symbol *symbol;
	struct lk_symbol **slot;
	size_t length;

	/* The name's record is shared by every file that mentions it. */
	length = strlen(name);
	symbol = zc_hash_get(&ctx->symbol_table, name, length);
	if (symbol != NULL)
		return symbol;

	/* The first mention creates it: undefined, in creation order. */
	symbol = symbol_new(ctx, name);
	zc_hash_put(&ctx->symbol_table, symbol->name, length, symbol);
	slot = zc_vec_push(&ctx->globals);
	*slot = symbol;

	/* Succeeded: the new record. */
	return symbol;
}

/* Rewrites an undefined reference's name when --wrap applies: S -> __wrap_S, __real_S -> S. */
static const char *
wrapped_reference_name(
	struct lk_ctx *ctx,
	const char *name)
{
	char *wrapped;
	const char *inner;
	size_t length;
	void *found;
	int differs;

	/* Fast path when no --wrap option was given. */
	if (ctx->options->wrap_names.count == 0)
		return name;

	/* A reference to a wrapped symbol S resolves to __wrap_S. */
	length = strlen(name);
	found = zc_hash_get(&ctx->wrapped_names, name, length);
	if (found != NULL) {
		wrapped = zc_arena_alloc(&ctx->arena, 7U + length + 1U, 1);
		memcpy(wrapped, "__wrap_", 7U);
		memcpy(wrapped + 7U, name, length + 1U);
		return wrapped;
	}

	/* A reference to __real_S for a wrapped symbol S resolves to S. */
	differs = strncmp(name, "__real_", 7U);
	if (differs == 0) {
		inner = name + 7U;
		found = zc_hash_get(&ctx->wrapped_names, inner, strlen(inner));
		if (found != NULL)
			return inner;
	}

	/* Any other name is unchanged. */
	return name;
}

/* Makes an undefined symbol record in the arena, with every slot index "none". */
static struct lk_symbol *
symbol_new(
	struct lk_ctx *ctx,
	const char *name)
{
	struct lk_symbol *symbol;

	/* The arena zero-fills, which is UNDEFINED, default visibility and no references. */
	symbol = zc_arena_alloc(&ctx->arena, sizeof(*symbol), 8);
	symbol->name = zc_arena_strndup(&ctx->arena, name, strlen(name));
	symbol->state = LK_SYM_UNDEFINED;
	symbol->binding = ZC_STB_WEAK;
	symbol->visibility = ZC_STV_DEFAULT;

	/* No GOT, PLT or TLS slot yet. */
	symbol->got_index = LK_NONE;
	symbol->plt_index = LK_NONE;
	symbol->tls_gd_index = LK_NONE;
	symbol->tls_ie_index = LK_NONE;
	symbol->tls_desc_index = LK_NONE;

	/* Succeeded: the new record. */
	return symbol;
}

/* Private symbol for an STB_LOCAL entry. */
static struct lk_symbol *
symbol_local(
	struct lk_ctx *ctx,
	struct lk_file *file,
	uint32_t index)
{
	const struct zc_obj_symbol *entry;
	struct lk_symbol *symbol;

	/* A local symbol is its file's own: a record that no table finds. */
	entry = zc_obj_symbol_at(file->object, index);
	symbol = symbol_new(ctx, entry->name);
	symbol->is_local = 1;
	symbol->binding = ZC_STB_LOCAL;
	symbol->type = entry->type;
	merge_visibility(symbol, entry->visibility);
	symbol->file = file;
	symbol->object_symbol = index;
	symbol->size = entry->size;

	/* An undefined local names nothing the link can find. */
	if (entry->section == ZC_OBJ_UNDEF)
		return symbol;

	/* An absolute value has no section. */
	if (entry->section == ZC_OBJ_ABS) {
		symbol->state = LK_SYM_DEFINED;
		symbol->value = entry->value;
		return symbol;
	}

	/* A local symbol cannot be a common one: nothing could share it. */
	if (entry->section == ZC_OBJ_COMMON) {
		zc_error(ctx->diag, NULL, "%s: common symbol `%s' is not global", file->name, entry->name);
		return symbol;
	}

	/* A defined local sits in a section of its object (a section's own symbol has value 0). */
	if (entry->section >= file->object->sections.count) {
		zc_error(ctx->diag, NULL, "%s: symbol `%s' is in a section that does not exist", file->name, entry->name);
		return symbol;
	}
	symbol->state = LK_SYM_DEFINED;
	symbol->section = &file->sections[entry->section];
	symbol->value = entry->value;

	/* Succeeded: the local symbol. */
	return symbol;
}

/* The table above. */
static int
merge_definition(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol,
	struct lk_file *file,
	uint32_t index,
	const struct zc_obj_symbol *entry)
{
	const char *first_name;
	int is_common;
	int is_weak;

	/* A tentative (common) definition, a weak definition and a strong one are different kinds. */
	is_common = 0;
	if (entry->section == ZC_OBJ_COMMON)
		is_common = 1;
	is_weak = 0;
	if (entry->binding == ZC_STB_WEAK)
		is_weak = 1;

	/* No definition yet, or only a shared object's: this definition wins, as an object beats a shared object. */
	if (symbol->state == LK_SYM_UNDEFINED || symbol->state == LK_SYM_SHARED || symbol->state == LK_SYM_SYNTHETIC) {
		if (is_common != 0)
			take_common(symbol, file, index, entry);
		else
			take_definition(symbol, file, index, entry);

		/* Succeeded: the symbol has its first definition. */
		return 0;
	}

	/* A common symbol already there. */
	if (symbol->state == LK_SYM_COMMON) {
		if (is_common != 0) {
			/* Two tentative definitions share one place of the larger size and alignment. */
			if (entry->size > symbol->size)
				symbol->size = entry->size;
			if (entry->value > symbol->common_align)
				symbol->common_align = entry->value;
			if (entry->binding == ZC_STB_GLOBAL)
				symbol->binding = ZC_STB_GLOBAL;
		} else if (is_weak != 0) {
			/* A weak definition does not replace a tentative one. */
			return 0;
		} else {
			/* A strong definition replaces it, with a warning when the common was larger. */
			if (symbol->size > entry->size)
				zc_warning(ctx->diag, NULL, "%s: common symbol `%s' is larger than its definition in %s", symbol->file->name, symbol->name, file->name);
			take_definition(symbol, file, index, entry);
		}

		/* Succeeded: the symbol is the merged common symbol or the strong definition. */
		return 0;
	}

	/* A definition already there: the rest decides by strength. */
	if (is_common != 0) {
		/* A tentative definition yields to a strong definition and beats a weak one. */
		if (symbol->binding == ZC_STB_WEAK) {
			take_common(symbol, file, index, entry);
		} else if (entry->size > symbol->size) {
			zc_warning(ctx->diag, NULL, "%s: common symbol `%s' is larger than its definition in %s", file->name, symbol->name, symbol->file->name);
		}
		return 0;
	}
	if (is_weak != 0) {
		/* A weak definition never replaces one: the first stays. */
		return 0;
	}
	if (symbol->binding == ZC_STB_WEAK) {
		/* A strong definition replaces a weak one. */
		take_definition(symbol, file, index, entry);
		return 0;
	}

	/* Two strong definitions of one name cannot both be kept. */
	first_name = symbol->file->name;
	zc_error(ctx->diag, NULL, "multiple definition of `%s': defined in %s and in %s", symbol->name, first_name, file->name);
	return -1;
}

/* Makes the symbol a definition in a section (or an absolute one) of file. */
static void
take_definition(
	struct lk_symbol *symbol,
	struct lk_file *file,
	uint32_t index,
	const struct zc_obj_symbol *entry)
{
	/* Whose definition it is and what kind of thing it names. */
	symbol->state = LK_SYM_DEFINED;
	symbol->binding = entry->binding;
	symbol->type = entry->type;
	symbol->file = file;
	symbol->object_symbol = index;
	symbol->synthetic_section = NULL;
	symbol->common_align = 0;

	/* Where it is: a section's offset, or an absolute value. */
	symbol->section = NULL;
	if (entry->section != ZC_OBJ_ABS)
		symbol->section = &file->sections[entry->section];
	symbol->value = entry->value;
	symbol->size = entry->size;
}

/* Makes the symbol a tentative (common) definition: its size and alignment, placed later. */
static void
take_common(
	struct lk_symbol *symbol,
	struct lk_file *file,
	uint32_t index,
	const struct zc_obj_symbol *entry)
{
	/* Whose definition it is; the place is chosen when the commons are allocated. */
	symbol->state = LK_SYM_COMMON;
	symbol->binding = entry->binding;
	symbol->type = entry->type;
	symbol->file = file;
	symbol->object_symbol = index;
	symbol->synthetic_section = NULL;
	symbol->section = NULL;
	symbol->value = 0;

	/* A common symbol's value is its alignment. */
	symbol->size = entry->size;
	symbol->common_align = entry->value;
}

/* Records an undefined reference to a symbol. */
static void
merge_reference(
	struct lk_symbol *symbol,
	struct lk_file *file,
	uint32_t index,
	const struct zc_obj_symbol *entry)
{
	/* The first file to mention an undefined name is the one an error names; its use gives the type. */
	if (symbol->file == NULL) {
		symbol->file = file;
		symbol->object_symbol = index;
		symbol->type = entry->type;
	}

	/* A non-weak reference makes a missing definition an error; the binding of an undefined symbol is weak only while every reference is. */
	if (entry->binding == ZC_STB_GLOBAL) {
		symbol->referenced_strongly = 1;
		if (symbol->state == LK_SYM_UNDEFINED)
			symbol->binding = ZC_STB_GLOBAL;
	}
}

/* References the -u names and the entry symbol, so that the archive search loads the members that define them. */
static void
reference_option_names(
	struct lk_ctx *ctx)
{
	const struct lk_options *options;
	const char *name;
	size_t index;

	/* The -u names, in the order of the command line. */
	options = ctx->options;
	for (index = 0; index < options->undefined_names.count; index++) {
		name = *(const char **)zc_vec_at(&options->undefined_names, index);
		lk_symbol_reference(ctx, name);
	}

	/* With a linker script, the names its expressions use and it does not assign are wanted as if -u had named them. */
	if (ctx->script != NULL)
		reference_script_names(ctx);

	/* The entry; a shared object and a relocatable output look for one only when it was named. */
	name = lk_entry_name(ctx);
	if (name == NULL)
		return;
	if (options->entry_given == 0 && (options->kind == LK_OUTPUT_SHARED || options->kind == LK_OUTPUT_RELOCATABLE))
		return;
	lk_symbol_reference(ctx, name);
}

/* References each symbol the linker script's expressions use and the script does not assign. */
static void
reference_script_names(
	struct lk_ctx *ctx)
{
	const struct lk_script *script;
	const char *name;
	const char *assigned;
	size_t index;
	size_t other;
	int found;
	int status;

	/* In the order the script first names them. */
	script = ctx->script;
	for (index = 0; index < script->referenced_names.count; index++) {
		name = *(const char **)zc_vec_at(&script->referenced_names, index);

		/* A name the script assigns comes from the script, not from an archive. */
		found = 0;
		for (other = 0; other < script->assigned_names.count; other++) {
			assigned = *(const char **)zc_vec_at(&script->assigned_names, other);
			status = strcmp(name, assigned);
			if (status == 0)
				found = 1;
		}
		if (found == 0)
			lk_symbol_reference(ctx, name);
	}
}

/* Makes a strong reference of each name whose strong definition went with a dropped COMDAT group and that no object defines otherwise. */
static void
settle_dropped(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;
	size_t index;

	/* The copies of a group may hold different names; the file that lost its copy may still use a name that the kept one lacks. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->dropped_strongly == 0)
			continue;
		if (symbol->state != LK_SYM_UNDEFINED && symbol->state != LK_SYM_SHARED)
			continue;

		/* The entry is undefined with the binding it had. */
		symbol->referenced_strongly = 1;
		if (symbol->state == LK_SYM_UNDEFINED)
			symbol->binding = ZC_STB_GLOBAL;
	}
}

/* Keeps the most constraining visibility of a symbol. */
static void
merge_visibility(
	struct lk_symbol *symbol,
	unsigned visibility)
{
	unsigned rank;
	unsigned current;

	/* Hidden (and internal, treated as hidden) beats protected beats default. */
	rank = visibility_rank(visibility);
	current = visibility_rank(symbol->visibility);
	if (rank <= current)
		return;

	/* Records the stronger one in its canonical form. */
	if (rank == 2U)
		symbol->visibility = ZC_STV_HIDDEN;
	else
		symbol->visibility = ZC_STV_PROTECTED;
}

/* Ranks a visibility: default 0, protected 1, hidden and internal 2. */
static unsigned
visibility_rank(
	unsigned visibility)
{
	/* [GABI] "Symbol Visibility": hidden and internal restrict the most, protected next. */
	if (visibility == ZC_STV_HIDDEN || visibility == ZC_STV_INTERNAL)
		return 2U;
	if (visibility == ZC_STV_PROTECTED)
		return 1U;

	/* Default. */
	return 0;
}

/* Discards the sections of COMDAT groups another file already kept. */
static int
apply_comdat(
	struct lk_ctx *ctx,
	struct lk_file *file)
{
	const struct zc_obj_section *section;
	struct lk_file *kept;
	unsigned char *losers;
	const char *name;
	size_t length;
	uint32_t count;
	uint32_t index;
	uint32_t flags;
	uint32_t group;

	/* One flag for each section: set for a group that another file kept. */
	count = (uint32_t)file->object->sections.count;
	losers = zc_arena_alloc(&ctx->arena, count, 1);

	/* Looks at each group: the first file to bring a signature keeps its group. */
	for (index = 1; index < count; index++) {
		section = zc_obj_section_at(file->object, index);
		if (section->type != ZC_SHT_GROUP)
			continue;

		/* The group's contents start with a flags word. */
		if (section->data.length < 4U) {
			zc_error(ctx->diag, NULL, "%s: group section %lu is malformed", file->name, (unsigned long)index);
			return -1;
		}
		flags = (uint32_t)zc_get_endian(section->data.data, 4, ctx->target->big_endian);

		/* Only COMDAT groups are kept once; any other group is just a set of sections. */
		if ((flags & ZC_GRP_COMDAT) == 0)
			continue;

		/* The signature is a symbol of this object. */
		if (section->info == 0 || section->info >= file->object->symbols.count) {
			zc_error(ctx->diag, NULL, "%s: group section %lu names a signature symbol that does not exist", file->name, (unsigned long)index);
			return -1;
		}
		name = group_signature(file, section->info);
		length = strlen(name);

		/* The first group with a signature stays; a later one in another file is dropped. */
		kept = zc_hash_get(&ctx->comdat, name, length);
		if (kept == NULL) {
			name = zc_arena_strndup(&ctx->arena, name, length);
			zc_hash_put(&ctx->comdat, name, length, file);
		} else if (kept != file) {
			losers[index] = 1;
			file->sections[index].discarded = 1;
		}
	}

	/* Discards the members of the dropped groups. */
	for (index = 1; index < count; index++) {
		section = zc_obj_section_at(file->object, index);
		group = section->group;
		if (group == ZC_OBJ_NONE || group >= count)
			continue;
		if (losers[group] != 0)
			file->sections[index].discarded = 1;
	}

	/* Succeeded: only the groups this file keeps have members left. */
	return 0;
}

/* Returns the name that a group's signature symbol gives the group. */
static const char *
group_signature(
	const struct lk_file *file,
	uint32_t index)
{
	const struct zc_obj_symbol *symbol;
	const struct zc_obj_section *section;

	/* The symbol's own name. */
	symbol = zc_obj_symbol_at(file->object, index);
	if (symbol->name[0] != '\0' || symbol->type != ZC_STT_SECTION)
		return symbol->name;

	/* A section symbol has no name of its own; one of no section of the file stays without a name. */
	if (symbol->section == ZC_OBJ_UNDEF || symbol->section >= file->object->sections.count)
		return symbol->name;

	/* It stands for its section, whose name is the group's: an assembler signs a group so when the group and a member have one name. */
	section = zc_obj_section_at(file->object, symbol->section);
	return section->name;
}

/* Adds a shared object's dynamic symbols as shared definitions and references. */
static int
add_shared_symbols(
	struct lk_ctx *ctx,
	struct lk_file *file)
{
	const struct zc_obj_symbol *entry;
	struct lk_symbol *symbol;
	uint32_t count;
	uint32_t index;

	/* Walks the dynamic symbols after the null symbol. */
	count = (uint32_t)file->object->symbols.count;
	for (index = 1; index < count; index++) {
		entry = zc_obj_symbol_at(file->object, index);

		/* Only global and weak names with a visibility other modules can see. */
		if (entry->binding != ZC_STB_GLOBAL && entry->binding != ZC_STB_WEAK)
			continue;
		if (entry->visibility != ZC_STV_DEFAULT && entry->visibility != ZC_STV_PROTECTED)
			continue;

		/* The name is in a shared object's table, defined or not: an executable that defines it too is found first at run time, so it is exported. */
		symbol = symbol_get(ctx, entry->name);
		file->symbols[index] = symbol;
		symbol->referenced_by_shared = 1;

		/*
		 * An undefined entry is the shared object's own need, not a definition; one that is not weak and asks for no
		 * version may take an archive member, whose definition has none.
		 */
		if (entry->section == ZC_OBJ_UNDEF) {
			/* The first such reference makes the archives worth another search. */
			if (entry->binding == ZC_STB_GLOBAL && entry->versioned == 0 && symbol->wanted_by_shared == 0) {
				symbol->wanted_by_shared = 1;
				ctx->archives_searched = 0;
			}

			continue;
		}

		/* A definition fills an undefined name; an object's definition (or an earlier shared one) stays. */
		if (symbol->state != LK_SYM_UNDEFINED)
			continue;
		symbol->state = LK_SYM_SHARED;
		symbol->binding = entry->binding;
		symbol->type = entry->type;
		symbol->file = file;
		symbol->object_symbol = index;
		symbol->section = NULL;
		symbol->value = entry->value;
		symbol->size = entry->size;
	}

	/* Succeeded: the shared object's names are in the table. */
	return 0;
}

/* Allocates the COMMON symbols in the synthetic .bss. */
static void
allocate_commons(
	struct lk_ctx *ctx)
{
	struct lk_file *common_file;
	struct lk_input_section *bss;
	struct lk_symbol *symbol;
	uint64_t alignment;
	uint64_t offset;
	size_t index;

	/* The synthetic file is the first file and its .bss is the first section after the null one. */
	common_file = *(struct lk_file **)zc_vec_at(&ctx->files, 0);
	bss = &common_file->sections[1];

	/* Places each common symbol in the order the names were first seen, at its alignment. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state != LK_SYM_COMMON)
			continue;

		/* A tentative definition in thread-local storage would need a place in .tbss, which the linker does not make. */
		if (symbol->type == ZC_STT_TLS) {
			zc_error(ctx->diag, NULL, "%s: thread-local common symbol `%s' is not supported", symbol->file->name, symbol->name);
			continue;
		}

		/* The alignment is a power of two (the reader checks it); a bad one from an in-memory object is an error. */
		alignment = symbol->common_align;
		if (alignment == 0)
			alignment = 1;
		if (zc_is_power_of_two(alignment) == 0) {
			zc_error(ctx->diag, NULL, "%s: common symbol `%s' has an alignment that is not a power of two", symbol->file->name, symbol->name);
			continue;
		}

		/* The next free offset, rounded up; an offset that does not fit 64 bits is an error. */
		offset = zc_align_up(bss->section->size, alignment);
		if (offset == 0 && bss->section->size != 0) {
			zc_error(ctx->diag, NULL, "%s: the common symbols are too large", symbol->file->name);
			continue;
		}
		if (symbol->size > UINT64_MAX - offset) {
			zc_error(ctx->diag, NULL, "%s: the common symbols are too large", symbol->file->name);
			continue;
		}

		/* The symbol now lives in the .bss of the synthetic file, which grows to hold it. */
		bss->section->size = offset + symbol->size;
		if (alignment > bss->section->align)
			bss->section->align = alignment;
		symbol->state = LK_SYM_DEFINED;
		symbol->file = common_file;
		symbol->object_symbol = 0;
		symbol->section = bss;
		symbol->value = offset;
		symbol->common_align = 0;

		/* A tentative definition is an object, whatever type the compiler wrote for it. */
		if (symbol->type == ZC_STT_COMMON || symbol->type == ZC_STT_NOTYPE)
			symbol->type = ZC_STT_OBJECT;
	}
}

/* Reports the undefined symbols that remain errors. */
static int
check_undefined(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;
	unsigned long errors_before;
	size_t index;
	int from_loader;

	/* Looks at each name in the order it was first seen. */
	errors_before = ctx->diag->error_count;
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);

		/* Only a name that some kept relocation needs, with a reference that is not weak, can be an error; a weak reference becomes 0. */
		if (symbol->state != LK_SYM_UNDEFINED)
			continue;
		if (symbol->referenced_strongly == 0)
			continue;
		if (symbol->live_references == 0)
			continue;

		/* The function that finds a thread-local variable comes from the loader, which is not an input; a static executable has no loader. */
		if (ctx->options->kind != LK_OUTPUT_EXEC) {
			from_loader = is_loader_name(symbol->name);
			if (from_loader != 0 && symbol->visibility == ZC_STV_DEFAULT)
				continue;
		}

		/* A shared object may leave a name to the run-time loader, unless the name is not visible to other modules or --no-undefined asks for every definition. */
		if (ctx->options->kind == LK_OUTPUT_SHARED) {
			if (symbol->visibility == ZC_STV_HIDDEN || symbol->visibility == ZC_STV_PROTECTED) {
				zc_error(ctx->diag, NULL, "hidden symbol `%s' is not defined", symbol->name);
				continue;
			}
			if (ctx->options->no_undefined == 0)
				continue;
		}

		/* An executable, and a shared object under --no-undefined, has to define everything it uses. */
		report_undefined(ctx, symbol);
	}

	/* Reports whether any name was missing. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: everything the output needs is defined or left to the loader. */
	return 0;
}

/* Reports hidden definitions of an executable that a needed shared object strongly references. */
static int
check_shared_hidden_references(
	struct lk_ctx *ctx)
{
	const struct lk_file *file;
	const struct zc_obj_symbol *entry;
	const struct lk_symbol *symbol;
	unsigned long errors_before;
	size_t file_index;
	uint32_t index;
	int defined_by_shared;

	/* Only an executable binds a needed shared object's undefined reference against its own hidden definition. */
	if (ctx->options->kind != LK_OUTPUT_PIE)
		return 0;

	/* Checks every needed shared object's strong undefined references. */
	errors_before = ctx->diag->error_count;
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_SHARED || file->needed == 0)
			continue;
		for (index = 1; index < file->object->symbols.count; index++) {
			entry = zc_obj_symbol_at(file->object, index);
			if (entry->section != ZC_OBJ_UNDEF || entry->binding != ZC_STB_GLOBAL)
				continue;
			symbol = file->symbols[index];
			if (symbol == NULL)
				continue;
			if (symbol->state != LK_SYM_DEFINED && symbol->state != LK_SYM_COMMON)
				continue;
			if (symbol->visibility != ZC_STV_HIDDEN)
				continue;
			defined_by_shared = needed_shared_defines(ctx, symbol);
			if (defined_by_shared != 0)
				continue;
			zc_error(ctx->diag, NULL, "hidden symbol `%s' in %s is referenced by %s", symbol->name, symbol->file->name, file->name);
		}
	}

	/* Reports whether any hidden definition was referenced by a shared object. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: no needed shared object references a hidden definition. */
	return 0;
}

/* Tells whether any needed shared object defines symbol: 1 or 0. */
static int
needed_shared_defines(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	const struct lk_file *file;
	const struct zc_obj_symbol *entry;
	size_t file_index;
	uint32_t index;

	/* Searches every needed shared object for a non-undefined entry matching symbol. */
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_SHARED || file->needed == 0)
			continue;
		for (index = 1; index < file->object->symbols.count; index++) {
			if (file->symbols[index] != symbol)
				continue;
			entry = zc_obj_symbol_at(file->object, index);
			if (entry->section != ZC_OBJ_UNDEF)
				return 1;
		}
	}

	/* No needed shared object defines the symbol. */
	return 0;
}

/* Tells whether the run-time loader gives a name to every program: 1 or 0. */
static int
is_loader_name(
	const char *name)
{
	size_t index;

	/* Compares with each of the loader's names. */
	for (index = 0; index < ZC_COUNTOF(lk_loader_names); index++) {
		if (strcmp(lk_loader_names[index], name) == 0)
			return 1;
	}

	/* An input has to define it. */
	return 0;
}

/* Reports a name that no input defines, once for each object that refers to it with a reference that is not weak. */
static void
report_undefined(
	struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	const struct lk_file *file;
	const struct zc_obj_symbol *entry;
	const char *file_name;
	size_t file_index;
	size_t index;
	int reported;

	/* Looks through the objects in link order, and keeps the name of the first one that has the symbol. */
	reported = 0;
	file_name = NULL;
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		for (index = 1; index < file->object->symbols.count; index++) {
			if (file->symbols[index] != symbol)
				continue;
			if (file_name == NULL)
				file_name = file->name;

			/* An object may have the name in several entries, of which a weak one says nothing about the others. */
			entry = zc_obj_symbol_at(file->object, (uint32_t)index);
			if (entry->binding != ZC_STB_GLOBAL)
				continue;

			/* A definition that went with a dropped COMDAT group is one more use; any other is not. */
			if (entry->section != ZC_OBJ_UNDEF) {
				if (entry->section >= file->object->sections.count)
					continue;
				if (file->sections[entry->section].discarded == 0)
					continue;
			}
			zc_error(ctx->diag, NULL, "%s: undefined reference to `%s'", file->name, symbol->name);
			reported = 1;
			break;
		}
	}
	if (reported != 0)
		return;

	/* The command line can make a name strong that the objects refer to weakly: the first object that has it is named. */
	if (file_name == NULL)
		file_name = "<unknown>";
	zc_error(ctx->diag, NULL, "%s: undefined reference to `%s'", file_name, symbol->name);
}

/* Marks the symbols the dynamic symbol table must hold: the names an output imports and the names it exports. */
static void
mark_dynamic_needs(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;
	size_t index;
	int dynamic;
	int exported;

	/* A static executable has no dynamic symbol table. */
	if (ctx->options->kind == LK_OUTPUT_EXEC)
		return;

	/* Looks at each name in creation order. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);

		/* An import: a name a shared object defines, or an undefined one the output leaves to the loader, that some kept relocation uses. */
		if (symbol->state == LK_SYM_SHARED || symbol->state == LK_SYM_UNDEFINED) {
			if (symbol->live_references == 0)
				continue;
			dynamic = lk_symbol_is_dynamic(ctx, symbol);
			if (dynamic == 0)
				continue;
			symbol->needs |= LK_NEED_DYNSYM;
			continue;
		}

		/* An export: only a definition other modules can see. */
		exported = lk_symbol_is_exported(ctx, symbol);
		if (exported != 0)
			symbol->needs |= LK_NEED_DYNSYM;
	}
}

/*
 * Reads each --export-dynamic-symbol-list file of the options into ctx->export_patterns: one name (a glob) a line, an empty line and a `#' comment skipped.  0, or -1 after a diagnostic (a file that cannot be read).
 */
int
lk_export_lists_load(
	struct lk_ctx *ctx)
{
	const char *path;
	size_t index;
	int failed;
	int status;

	/* Each file in the order given; a file that cannot be read is reported and the others are still read. */
	failed = 0;
	for (index = 0; index < ctx->options->export_dynamic_lists.count; index++) {
		path = *(const char **)zc_vec_at(&ctx->options->export_dynamic_lists, index);
		status = export_list_read(ctx, path);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether every file was read. */
	if (failed != 0)
		return -1;

	/* Succeeded: the names are in the table. */
	return 0;
}

/* Reads one list file: 0 or -1 after a diagnostic.  The text is either one name a line, or a list of names between braces, each ended by a semicolon; comments (`#` to the end of the line, and C comments) are blanks in both. */
static int
export_list_read(
	struct lk_ctx *ctx,
	const char *path)
{
	struct zc_buf contents;
	const char **slot;
	const char *name;
	unsigned char *text;
	size_t length;
	size_t position;
	size_t start;
	size_t end;
	int braces;
	int error;

	/* Reads the whole file. */
	zc_buf_init(&contents);
	error = zc_file_read(path, &contents);
	if (error != 0) {
		zc_error(ctx->diag, NULL, "%s: cannot read: %s", path, strerror(error));
		zc_buf_free(&contents);
		return -1;
	}

	/* Comments become blanks (a newline stays one), so what is left is names and separators. */
	text = contents.data;
	length = contents.length;
	for (position = 0; position < length; position++) {
		if (text[position] == '#') {
			while (position < length && text[position] != '\n') {
				text[position] = ' ';
				position++;
			}
		} else if (text[position] == '/' && position + 1U < length && text[position + 1U] == '*') {
			text[position] = ' ';
			text[position + 1U] = ' ';
			position += 2U;
			while (position < length && !(text[position] == '*' && position + 1U < length && text[position + 1U] == '/')) {
				if (text[position] != '\n')
					text[position] = ' ';
				position++;
			}
			if (position < length) {
				text[position] = ' ';
				if (position + 1U < length)
					text[position + 1U] = ' ';
				position++;
			}
		}
	}

	/* A list that starts with an opening brace is the form `{ name; ... };`; any other is a name a line. */
	braces = 0;
	for (position = 0; position < length; position++) {
		if (text[position] == ' ' || text[position] == '\t' || text[position] == '\r' || text[position] == '\n')
			continue;
		if (text[position] == '{')
			braces = 1;
		break;
	}

	/* Takes the names: they end at a blank or a separator (a semicolon or a brace) in the form with braces, and at the end of the line in the other. */
	position = 0;
	while (position < length) {
		while (position < length && (text[position] == ' ' || text[position] == '\t' || text[position] == '\r' || text[position] == '\n' ||
		    (braces != 0 && (text[position] == ';' || text[position] == '{' || text[position] == '}'))))
			position++;
		start = position;
		while (position < length && text[position] != '\n') {
			if (braces != 0 && (text[position] == ' ' || text[position] == '\t' || text[position] == '\r' || text[position] == ';' || text[position] == '{' || text[position] == '}'))
				break;
			position++;
		}
		end = position;

		/* In the form of a name a line, the blanks at the end of the line are not part of the name. */
		while (end > start && (text[end - 1U] == ' ' || text[end - 1U] == '\t' || text[end - 1U] == '\r'))
			end--;
		if (end == start)
			continue;

		/* The name, kept in the link's arena. */
		name = zc_arena_strndup(&ctx->arena, (const char *)text + start, end - start);
		slot = zc_vec_push(&ctx->export_patterns);
		*slot = name;
	}

	/* The bytes were copied, so they can go. */
	zc_buf_free(&contents);

	/* Succeeded: the file's names are in the table. */
	return 0;
}

/* Tells whether a name is one the export lists name (a glob each): 1 or 0. */
static int
export_list_matches(
	const struct lk_ctx *ctx,
	const char *name)
{
	const char *pattern;
	size_t index;
	int status;

	/* Each pattern in turn. */
	for (index = 0; index < ctx->export_patterns.count; index++) {
		pattern = *(const char **)zc_vec_at(&ctx->export_patterns, index);
		status = fnmatch(pattern, name, 0);
		if (status == 0)
			return 1;
	}

	/* No pattern matches. */
	return 0;
}

/* Checks that the entry symbol is defined. */
static int
check_entry(
	struct lk_ctx *ctx)
{
	const struct lk_symbol *symbol;
	const char *name;

	/* A shared object, or a link without an entry name, needs none. */
	if (ctx->options->kind == LK_OUTPUT_SHARED)
		return 0;
	name = lk_entry_name(ctx);
	if (name == NULL)
		return 0;

	/* The entry must be defined by an input or by the linker. */
	symbol = lk_symbol_lookup(ctx, name);
	if (symbol != NULL) {
		if (symbol->state == LK_SYM_DEFINED || symbol->state == LK_SYM_SYNTHETIC)
			return 0;
	}
	zc_error(ctx->diag, NULL, "entry symbol `%s' not defined", name);

	/* The output has no place to start. */
	return -1;
}

/* Only when referenced. */
static void
define_synthetic(
	struct lk_ctx *ctx,
	const char *name,
	const struct zc_hash *alloc_sections)
{
	struct lk_symbol *symbol;
	const char *section_name;
	void *present;

	/* Only a name that no object defines; the output's own value replaces a shared object's, as each output has its own. */
	symbol = lk_symbol_lookup(ctx, name);
	if (symbol == NULL)
		return;
	if (symbol->state != LK_SYM_UNDEFINED && symbol->state != LK_SYM_SHARED)
		return;

	/* A static executable has no dynamic section. */
	if (strcmp(name, "_DYNAMIC") == 0 && ctx->options->kind == LK_OUTPUT_EXEC)
		return;

	/* The TOC base is a notion of the 64-bit PowerPC ABI only. */
	if (strcmp(name, ".TOC.") == 0 && ctx->target->arch != ZC_ARCH_PPC64)
		return;

	/* "__start_X" and "__stop_X" name the ends of a section X, so X has to exist. */
	section_name = NULL;
	if (strncmp(name, LK_START_PREFIX, strlen(LK_START_PREFIX)) == 0)
		section_name = name + strlen(LK_START_PREFIX);
	else if (strncmp(name, LK_STOP_PREFIX, strlen(LK_STOP_PREFIX)) == 0)
		section_name = name + strlen(LK_STOP_PREFIX);
	if (section_name != NULL) {
		if (is_c_identifier(section_name) == 0)
			return;
		present = NULL;
		if (alloc_sections != NULL)
			present = zc_hash_get(alloc_sections, section_name, strlen(section_name));
		if (present == NULL)
			return;
	}

	/* The address is chosen when the output is laid out; here the name is only taken. */
	symbol->state = LK_SYM_SYNTHETIC;
	symbol->binding = ZC_STB_GLOBAL;
	symbol->type = ZC_STT_NOTYPE;
	symbol->visibility = ZC_STV_HIDDEN;
	symbol->section = NULL;
	symbol->synthetic_section = NULL;
	symbol->value = 0;
	symbol->size = 0;

	/* The table of the GOT exists whenever the symbol that names it, or the TOC base inside it, does. */
	if (strcmp(name, "_GLOBAL_OFFSET_TABLE_") == 0 || strcmp(name, ".TOC.") == 0)
		ctx->got_referenced = 1;
}

/* With a linker script, _GLOBAL_OFFSET_TABLE_ names the start of the table's section, wherever the script puts it. */
static void
define_script_got_symbol(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;

	/* Only when an input refers to the name and none defines it. */
	symbol = lk_symbol_lookup(ctx, "_GLOBAL_OFFSET_TABLE_");
	if (symbol == NULL)
		return;
	if (symbol->state != LK_SYM_UNDEFINED && symbol->state != LK_SYM_SHARED)
		return;

	/* A definition in the table's section, which the layout places like any other input section. */
	symbol->state = LK_SYM_DEFINED;
	symbol->binding = ZC_STB_GLOBAL;
	symbol->type = ZC_STT_NOTYPE;
	symbol->visibility = ZC_STV_HIDDEN;
	symbol->file = ctx->script_got->file;
	symbol->object_symbol = 0;
	symbol->section = ctx->script_got;
	symbol->synthetic_section = NULL;
	symbol->value = 0;
	symbol->size = 0;

	/* The table is then needed. */
	ctx->got_referenced = 1;
}

/* Records every kept allocated input section name in alloc_sections for O(1) lookup. */
static void
index_alloc_sections(
	const struct lk_ctx *ctx,
	struct zc_hash *alloc_sections)
{
	const struct lk_file *file;
	const struct zc_obj_section *section;
	size_t file_index;
	uint32_t index;

	/* Looks through the objects' sections once. */
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		for (index = 1; index < file->object->sections.count; index++) {
			section = file->sections[index].section;
			if (file->sections[index].discarded != 0)
				continue;
			if ((section->flags & ZC_SHF_ALLOC) == 0)
				continue;
			zc_hash_put(alloc_sections, section->name, strlen(section->name), (void *)section);
		}
	}
}

/* Tells whether loading an archive member would define a name that is undefined and strongly referenced, or wanted by a shared input: 1 or 0. */
static int
member_is_needed(
	const struct lk_ctx *ctx,
	const struct lk_archive *archive,
	size_t member)
{
	const struct zc_obj_symbol *entry;
	const struct lk_symbol *symbol;
	const struct zc_obj *object;
	void *first;
	size_t length;
	size_t index;

	/* Looks at the names the member defines. */
	object = archive->members[member].object;
	for (index = 1; index < object->symbols.count; index++) {
		entry = zc_vec_at(&object->symbols, index);
		if (entry->binding != ZC_STB_GLOBAL && entry->binding != ZC_STB_WEAK)
			continue;
		if (entry->section == ZC_OBJ_UNDEF)
			continue;

		/* Only a name some loaded file refers to, and does not yet have a definition. */
		symbol = lk_symbol_lookup(ctx, entry->name);
		if (symbol == NULL)
			continue;
		if (symbol->state != LK_SYM_UNDEFINED && symbol->state != LK_SYM_SHARED)
			continue;

		/* A shared object's definition is one, unless the name is not visible outside this output. */
		if (symbol->state == LK_SYM_SHARED && symbol->visibility == ZC_STV_DEFAULT)
			continue;

		/* Weak references alone take no member, of an object or of a shared input. */
		if (symbol->referenced_strongly == 0 && symbol->wanted_by_shared == 0)
			continue;

		/* When two members define the name, the first is the one that is loaded. */
		length = strlen(entry->name);
		first = zc_hash_get(&archive->index, entry->name, length);
		if (first != (void *)(size_t)(member + 1U))
			continue;

		/* This member satisfies a reference. */
		return 1;
	}

	/* The member defines nothing that is needed. */
	return 0;
}

/* For __start_X / __stop_X. */
static int
is_c_identifier(
	const char *name)
{
	size_t index;
	char letter;

	/* An identifier is not empty. */
	if (name[0] == '\0')
		return 0;

	/* It starts with a letter or '_', and continues with letters, digits and '_' (ASCII only). */
	for (index = 0; name[index] != '\0'; index++) {
		letter = name[index];
		if (letter == '_')
			continue;
		if (letter >= 'a' && letter <= 'z')
			continue;
		if (letter >= 'A' && letter <= 'Z')
			continue;
		if (index != 0 && letter >= '0' && letter <= '9')
			continue;
		return 0;
	}

	/* The name is a C identifier. */
	return 1;
}
