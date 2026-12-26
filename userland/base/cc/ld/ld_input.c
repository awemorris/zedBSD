/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The link's inputs: in-memory objects, object files, archives and shared
 * objects, classified by their first bytes, and archive members read
 * through the linker's own archive reader.
 *
 * Archives are read by the linker's own reader (lk_ar_read).
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "ld/ld_script.h"

/*
 * The first bytes of an archive and of an ELF file: the files are told
 * apart by them, whatever their names are.
 *
 * Values referenced: [GABI] 4.1, chapter 7 "Archive File" (ARMAG "!<arch>\n", SARMAG 8) and
 * "ELF Header" (e_ident[EI_MAG0..EI_MAG3]: 0x7f, 'E', 'L', 'F').
 */
#define LK_ARCHIVE_MAGIC	"!<arch>\n"
#define LK_ARCHIVE_MAGIC_SIZE	8U
#define LK_ELF_MAGIC_SIZE	4U

/* e_machine: two bytes at offset 18 in the byte order of e_ident[EI_DATA] ([GABI] 4.1, "ELF Header"). */
#define LK_ELF_MACHINE_OFFSET	18U

/*
 * How the inputs that follow a marker are taken.
 *
 * The markers among the inputs change it as the inputs are read in order; a
 * --push-state marker keeps a copy that the matching --pop-state brings back.
 */
struct input_state {
	int whole_archive;	/* archives are read whole (--whole-archive) */
	int as_needed;		/* shared objects are recorded only when used (--as-needed) */
	int archives_only;	/* shared objects are refused (-Bstatic) */
};

static int read_marker(struct lk_ctx *ctx, const struct lk_input *input, struct input_state *state, struct zc_vec *saved);
static int load_path(struct lk_ctx *ctx, const char *path, const struct input_state *state);
static struct lk_file *add_file(struct lk_ctx *ctx, enum lk_file_kind kind, struct zc_obj *object, const char *name, int owned);
static int open_archive(struct lk_ctx *ctx, const char *path, const unsigned char *bytes, size_t size, int whole_archive);
static int index_member(struct lk_ctx *ctx, struct lk_archive *archive, size_t member);
static const struct zc_target *file_target(const char *path);
static const struct zc_target *elf_target(const unsigned char *bytes, size_t size);
static const char *member_display_name(struct lk_ctx *ctx, const char *archive_path, const char *member_name);
static int is_elf(const unsigned char *bytes, size_t size);
static int is_archive(const unsigned char *bytes, size_t size);
static int load_object_bytes(struct lk_ctx *ctx, const unsigned char *bytes, size_t size, const char *path, const struct input_state *state);
static struct lk_file *find_shared(const struct lk_ctx *ctx, const char *soname);

/*
 * Initializes a link: tables, the target's relocation part, the base address (the target's static base for EXEC, else 0), and the synthetic "<common>" file with one NOBITS .bss for COMMON symbols.
 */
int
lk_ctx_init(
	struct lk_ctx *ctx,
	const struct lk_options *options,
	struct zc_diag *diag)
{
	struct lk_file *common_file;
	const struct zc_target *target;
	const char *wrap_name;
	size_t index;
	size_t length;
	uint32_t bss;
	uint32_t got;

	/* Starts from an all-zero link, so every field a later stage fills reads as "not made yet". */
	memset(ctx, 0, sizeof(*ctx));
	target = options->target;
	ctx->options = options;
	ctx->target = target;
	ctx->elf_flags = target->elf_flags;
	ctx->diag = diag;
	ctx->errors_at_start = diag->error_count;
	ctx->tls_ld_index = LK_NONE;

	/* A static executable is placed at the target's base, one a linker script lays out where the script says; the others are position independent and start at 0. */
	ctx->base = 0;
	if (options->kind == LK_OUTPUT_EXEC && options->script_file == NULL)
		ctx->base = target->static_base;

	/* Prepares the arena and the tables, so the link can be freed from any point after this. */
	zc_arena_init(&ctx->arena, 0);
	zc_vec_init(&ctx->files, sizeof(struct lk_file *));
	zc_vec_init(&ctx->archives, sizeof(struct lk_archive *));
	zc_hash_init(&ctx->symbol_table);
	zc_hash_init(&ctx->wrapped_names);
	zc_vec_init(&ctx->globals, sizeof(struct lk_symbol *));
	zc_hash_init(&ctx->comdat);
	zc_vec_init(&ctx->outputs, sizeof(struct lk_output_section *));
	zc_hash_init(&ctx->output_names);
	zc_vec_init(&ctx->segments, sizeof(struct lk_segment));
	zc_vec_init(&ctx->got, sizeof(struct lk_got_entry));
	zc_vec_init(&ctx->plt, sizeof(struct lk_plt_entry));
	zc_vec_init(&ctx->dyn_relocs, sizeof(struct lk_dyn_reloc));
	zc_vec_init(&ctx->dynsyms, sizeof(struct lk_symbol *));
	zc_vec_init(&ctx->needed, sizeof(const char *));
	zc_vec_init(&ctx->export_patterns, sizeof(const char *));
	zc_buf_init(&ctx->image);

	/* Indexes the symbols named by --wrap so undefined references can look them up in constant time. */
	for (index = 0; index < options->wrap_names.count; index++) {
		wrap_name = *(const char **)zc_vec_at(&options->wrap_names, index);
		length = strlen(wrap_name);
		wrap_name = zc_arena_strndup(&ctx->arena, wrap_name, length);
		zc_hash_put(&ctx->wrapped_names, wrap_name, length, (void *)wrap_name);
	}

	/* The synthetic file that holds the COMMON symbols: one NOBITS .bss that allocate_commons grows. */
	zc_obj_init(&ctx->common_object, target);
	bss = zc_obj_add_section(&ctx->common_object, ".bss", ZC_SHT_NOBITS, ZC_SHF_WRITE | ZC_SHF_ALLOC, 1, 0);
	if (bss != 1)
		zc_internal_error(__FILE__, __LINE__, "the common section is not the first real section");

	/* With a linker script the global offset table is a section of this file, so that the script can place it; added before the file takes its sections. */
	if (options->script_file != NULL) {
		got = zc_obj_add_section(&ctx->common_object, ".got", ZC_SHT_PROGBITS, ZC_SHF_WRITE | ZC_SHF_ALLOC, 1, 0);
		if (got != 2)
			zc_internal_error(__FILE__, __LINE__, "the GOT section is not the second real section");
	}
	common_file = add_file(ctx, LK_FILE_OBJECT, &ctx->common_object, "<common>", 0);
	if (common_file == NULL)
		zc_internal_error(__FILE__, __LINE__, "the common file was not made");
	if (options->script_file != NULL)
		ctx->script_got = &common_file->sections[2];

	/* The part of the linker that knows the target's relocations (the caller may supply its own). */
	ctx->ops = options->ops;
	if (ctx->ops == NULL)
		ctx->ops = lk_target_ops_for(target->arch);
	if (ctx->ops == NULL) {
		zc_error(diag, NULL, "the linker has no support for the target %s", target->name);
		return -1;
	}

	/* A linker script makes a static executable only, and is read now so that its names are known before the archives are searched. */
	if (options->script_file != NULL) {
		if (options->kind != LK_OUTPUT_EXEC) {
			zc_error(diag, NULL, "a linker script makes a static executable only");
			return -1;
		}
		ctx->script = lk_script_load(&ctx->arena, options->script_file, target, diag);
		if (ctx->script == NULL)
			return -1;
	}

	/* Succeeded: an empty link, with the "<common>" file as its first file. */
	return 0;
}

/*
 * Frees a link: the objects it owns (read from files, archive members not loaded included), its tables, arena and image.
 */
void
lk_ctx_free(
	struct lk_ctx *ctx)
{
	struct lk_archive *archive;
	struct lk_output_section *output;
	struct lk_file *file;
	size_t index;
	size_t member;

	/* Frees the objects the link read itself; the caller's in-memory objects are not the link's. */
	for (index = 0; index < ctx->files.count; index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, index);
		if (file->owned != 0) {
			zc_obj_free(file->object);
			free(file->object);
		}
	}

	/* Frees the archive members that were never loaded, and each archive's index. */
	for (index = 0; index < ctx->archives.count; index++) {
		archive = *(struct lk_archive **)zc_vec_at(&ctx->archives, index);
		for (member = 0; member < archive->member_count; member++) {
			if (archive->members[member].object != NULL) {
				zc_obj_free(archive->members[member].object);
				free(archive->members[member].object);
			}
		}
		zc_hash_free(&archive->index);
	}

	/* Frees what the output sections own; the sections themselves are in the arena. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		zc_vec_free(&output->members);
		zc_buf_free(&output->contents);
	}

	/* Frees the arrays of the linker script; the script itself is in the arena. */
	if (ctx->script != NULL)
		lk_script_free(ctx->script);

	/* Frees the tables, the "<common>" object, the arena and the image. */
	zc_vec_free(&ctx->files);
	zc_vec_free(&ctx->archives);
	zc_hash_free(&ctx->symbol_table);
	zc_hash_free(&ctx->wrapped_names);
	zc_vec_free(&ctx->globals);
	zc_hash_free(&ctx->comdat);
	zc_vec_free(&ctx->outputs);
	zc_hash_free(&ctx->output_names);
	zc_vec_free(&ctx->segments);
	zc_vec_free(&ctx->got);
	zc_vec_free(&ctx->plt);
	zc_vec_free(&ctx->dyn_relocs);
	zc_vec_free(&ctx->dynsyms);
	zc_vec_free(&ctx->needed);
	zc_vec_free(&ctx->export_patterns);
	zc_obj_free(&ctx->common_object);
	zc_buf_free(&ctx->image);
	zc_arena_free(&ctx->arena);
}

/*
 * Reads the inputs in command order: in-memory objects (borrowed), object files, archives (indexed, members loaded later) and shared objects, and adds each object and shared object's symbols to the table.
 */
int
lk_load_inputs(
	struct lk_ctx *ctx,
	const struct lk_input *inputs,
	size_t count)
{
	const struct lk_input *input;
	struct input_state state;
	struct input_state taken;
	struct zc_vec saved;
	struct lk_file *file;
	const char *name;
	size_t index;
	int status;
	int failed;

	/* At first archives are read as needed, and every shared object is allowed and recorded. */
	state.whole_archive = 0;
	state.as_needed = 0;
	state.archives_only = 0;
	zc_vec_init(&saved, sizeof(struct input_state));

	/* Reads the inputs in the order they were given; a failed one is reported and the rest are still read, to collect their errors. */
	failed = 0;
	for (index = 0; index < count; index++) {
		input = &inputs[index];

		/* A marker holds no file: it decides how the inputs after it are taken. */
		if (input->path == NULL && input->object == NULL) {
			status = read_marker(ctx, input, &state, &saved);
			if (status != 0)
				failed = 1;
			continue;
		}

		/* A file operand is read and classified; the input itself may ask for the whole archive. */
		if (input->object == NULL) {
			taken = state;
			if (input->whole_archive != 0)
				taken.whole_archive = 1;
			status = load_path(ctx, input->path, &taken);
			if (status != 0)
				failed = 1;
			continue;
		}

		/* An object already in memory must be for the target of the link. */
		name = input->name;
		if (name == NULL)
			name = "<object>";
		if (input->object->target == NULL || input->object->target->elf_machine != ctx->target->elf_machine) {
			zc_error(ctx->diag, NULL, "%s: the object is for a different CPU than the target", name);
			failed = 1;
			continue;
		}

		/* The caller keeps owning it; the link only reads it. */
		file = add_file(ctx, LK_FILE_OBJECT, input->object, name, 0);
		status = lk_symbols_add_file(ctx, file);
		if (status != 0)
			failed = 1;
	}

	/* A state that was kept and never brought back is no mistake. */
	zc_vec_free(&saved);

	/* Reports whether every input was read and added. */
	if (failed != 0)
		return -1;

	/* Succeeded: every input is a file or an archive of the link. */
	return 0;
}

/*
 * Returns the target of the first input that names a CPU, or NULL.
 */
const struct zc_target *
lk_inputs_target(
	const struct lk_input *inputs,
	size_t count)
{
	const struct zc_target *target;
	size_t index;

	/* The inputs in command order; markers name no CPU. */
	for (index = 0; index < count; index++) {
		if (inputs[index].object != NULL)
			return inputs[index].object->target;
		if (inputs[index].path == NULL)
			continue;
		target = file_target(inputs[index].path);
		if (target != NULL)
			return target;
	}

	/* No input names one. */
	return NULL;
}

/*
 * Tells whether the markers among the inputs read so far leave only archives for the next library: 1 or 0.
 */
int
lk_inputs_archives_only(
	const struct zc_vec *inputs)
{
	const struct lk_input *input;
	size_t skipped;
	size_t index;

	/* The last word decides, from the end backwards; the words between a --push-state and its --pop-state no longer count. */
	skipped = 0;
	for (index = inputs->count; index > 0; index--) {
		input = zc_vec_at(inputs, index - 1U);

		/* Counts the kept states whose words are passed over; one that is still open brings its words into force. */
		if (input->state_pop != 0) {
			skipped++;
			continue;
		}
		if (input->state_push != 0) {
			if (skipped != 0)
				skipped--;
			continue;
		}
		if (skipped != 0)
			continue;

		/* The last word that counts. */
		if (input->archives_only_start != 0)
			return 1;
		if (input->archives_only_end != 0)
			return 0;
	}

	/* No word says so: shared objects are taken. */
	return 0;
}

/*
 * Makes one archive member a file of the link and adds its symbols.
 */
int
lk_load_archive_member(
	struct lk_ctx *ctx,
	struct lk_archive *archive,
	size_t member)
{
	struct lk_archive_member *entry;
	struct lk_file *file;
	int status;

	/* The member is a file of the link from now on, and loaded once. */
	entry = &archive->members[member];
	entry->loaded = 1;

	/* For a relocatable output that keeps debug sections, expands zlib-compressed sections before joining. */
	if (ctx->options->kind == LK_OUTPUT_RELOCATABLE && ctx->options->strip == 0) {
		status = zc_elf_expand(entry->object, entry->name, ctx->diag);
		if (status != 0)
			return -1;
	}

	/* The file takes over the member's object, which the link frees from now on. */
	file = add_file(ctx, LK_FILE_OBJECT, entry->object, entry->name, 1);
	entry->object = NULL;

	/* Adds the member's symbols by the resolution rules. */
	status = lk_symbols_add_file(ctx, file);
	if (status != 0)
		return -1;

	/* Succeeded: the member's symbols are in the table. */
	return 0;
}

/* Changes how the inputs after a marker are taken: 0, or -1 after a diagnostic (a --pop-state without its --push-state). */
static int
read_marker(
	struct lk_ctx *ctx,
	const struct lk_input *input,
	struct input_state *state,
	struct zc_vec *saved)
{
	struct input_state *kept;

	/* The archives after the marker are read whole, or as needed again; a group changes nothing, since every archive is in one group anyway. */
	if (input->whole_archive_start != 0)
		state->whole_archive = 1;
	else if (input->whole_archive_end != 0)
		state->whole_archive = 0;

	/* The shared objects after the marker are recorded only when used, or in any case again. */
	if (input->as_needed_start != 0)
		state->as_needed = 1;
	else if (input->as_needed_end != 0)
		state->as_needed = 0;

	/* The libraries after the marker are archives only, or shared objects too. */
	if (input->archives_only_start != 0)
		state->archives_only = 1;
	else if (input->archives_only_end != 0)
		state->archives_only = 0;

	/* Keeps the state on top of the ones kept before. */
	if (input->state_push != 0) {
		kept = zc_vec_push(saved);
		*kept = *state;
	}

	/* Brings back the last state kept. */
	if (input->state_pop != 0) {
		if (saved->count == 0) {
			zc_error(ctx->diag, NULL, "--pop-state without a --push-state before it");
			return -1;
		}
		kept = zc_vec_at(saved, saved->count - 1U);
		*state = *kept;
		zc_vec_truncate(saved, saved->count - 1U);
	}

	/* Succeeded: the state is the one for the next input. */
	return 0;
}

/* Reads, classifies, adds. */
static int
load_path(
	struct lk_ctx *ctx,
	const char *path,
	const struct input_state *state)
{
	struct zc_buf contents;
	int error;
	int status;

	/* Reads the whole file. */
	zc_buf_init(&contents);
	error = zc_file_read(path, &contents);
	if (error != 0) {
		zc_error(ctx->diag, NULL, "%s: cannot read: %s", path, strerror(error));
		zc_buf_free(&contents);
		return -1;
	}

	/* An archive holds objects; an ELF file is one object or one shared object; nothing else is a link input. */
	if (is_archive(contents.data, contents.length) != 0) {
		status = open_archive(ctx, path, contents.data, contents.length, state->whole_archive);
	} else if (is_elf(contents.data, contents.length) != 0) {
		status = load_object_bytes(ctx, contents.data, contents.length, path, state);
	} else {
		zc_error(ctx->diag, NULL, "%s: file format not recognized", path);
		status = -1;
	}

	/* The bytes were copied into objects, so they can go. */
	zc_buf_free(&contents);
	if (status != 0)
		return -1;

	/* Succeeded: the file is an object, a shared object or an archive of the link. */
	return 0;
}

/* Reads an ELF file as an object or a shared object and adds it to the link. */
static int
load_object_bytes(
	struct lk_ctx *ctx,
	const unsigned char *bytes,
	size_t size,
	const char *path,
	const struct input_state *state)
{
	struct zc_obj *object;
	struct lk_file *file;
	const char *soname;
	int status;

	/* Reads the ELF file; the reader reports what is wrong with it. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, NULL);
	status = zc_elf_read(bytes, size, path, ctx->target, object, ctx->diag);
	if (status != 0) {
		zc_obj_free(object);
		free(object);
		return -1;
	}

	/* A relocatable file is an object of the link. */
	if (object->elf_type == ZC_ET_REL) {
		if (ctx->options->kind == LK_OUTPUT_RELOCATABLE && ctx->options->strip == 0) {
			status = zc_elf_expand(object, path, ctx->diag);
			if (status != 0) {
				zc_obj_free(object);
				free(object);
				return -1;
			}
		}
		file = add_file(ctx, LK_FILE_OBJECT, object, path, 1);
		status = lk_symbols_add_file(ctx, file);
		if (status != 0)
			return -1;

		/* Succeeded: the object's symbols are in the table. */
		return 0;
	}

	/* A shared object cannot be part of a static executable, nor of a relocatable output. */
	if (ctx->options->kind == LK_OUTPUT_EXEC || ctx->options->kind == LK_OUTPUT_RELOCATABLE) {
		zc_error(ctx->diag, NULL, "%s: cannot link a shared object into a %s", path, ctx->options->kind == LK_OUTPUT_EXEC ? "static executable" : "relocatable output");
		zc_obj_free(object);
		free(object);
		return -1;
	}

	/* After -Bstatic it is a mistake in any output: the name of the library was given for its archive. */
	if (state->archives_only != 0) {
		zc_error(ctx->diag, NULL, "%s: a shared object cannot stand after -Bstatic", path);
		zc_obj_free(object);
		free(object);
		return -1;
	}

	/* The shared object is known by its soname, or by its file name when it has none. */
	soname = object->soname;
	if (soname == NULL)
		soname = zc_path_basename(path);

	/* A second shared object with the same soname is the same library and is dropped; it is needed in any case when one of the two is named outside --as-needed. */
	file = find_shared(ctx, soname);
	if (file != NULL) {
		if (state->as_needed == 0)
			file->needed = 1;
		zc_obj_free(object);
		free(object);
		return 0;
	}

	/* The archives named before this shared object give the names wanted so far, so that the object does not take them first. */
	status = lk_search_archives(ctx);
	if (status != 0) {
		zc_obj_free(object);
		free(object);
		return -1;
	}

	/* Adds the shared object, which keeps its symbols in the table; under --as-needed the names that are used decide later whether it is needed. */
	file = add_file(ctx, LK_FILE_SHARED, object, path, 1);
	ctx->has_shared = 1;
	if (state->as_needed == 0)
		file->needed = 1;
	file->soname = zc_arena_strndup(&ctx->arena, soname, strlen(soname));
	status = lk_symbols_add_file(ctx, file);
	if (status != 0)
		return -1;

	/* Succeeded: the shared object's dynamic symbols are in the table. */
	return 0;
}

/* Returns the shared object of the link with this soname, or NULL. */
static struct lk_file *
find_shared(
	const struct lk_ctx *ctx,
	const char *soname)
{
	struct lk_file *file;
	size_t index;

	/* Compares with the shared objects read so far. */
	for (index = 0; index < ctx->files.count; index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, index);
		if (file->kind != LK_FILE_SHARED)
			continue;
		if (strcmp(file->soname, soname) == 0)
			return file;
	}

	/* No shared object has this soname. */
	return NULL;
}

/* Appends with arrays sized from the object. */
static struct lk_file *
add_file(
	struct lk_ctx *ctx,
	enum lk_file_kind kind,
	struct zc_obj *object,
	const char *name,
	int owned)
{
	struct lk_file *file;
	struct lk_file **slot;
	size_t section_count;
	size_t index;

	/* The file, its name and the identity of the object it stands for. */
	file = zc_arena_alloc(&ctx->arena, sizeof(*file), 8);
	file->kind = kind;
	file->name = zc_arena_strndup(&ctx->arena, name, strlen(name));
	file->object = object;
	file->owned = owned;
	file->order = (uint32_t)ctx->files.count;
	file->soname = NULL;
	file->needed = 0;

	/* One input section for each section of an object; a shared object takes part only through its dynamic symbols. */
	file->sections = NULL;
	if (kind == LK_FILE_OBJECT) {
		section_count = object->sections.count;
		file->sections = zc_arena_alloc(&ctx->arena, section_count * sizeof(struct lk_input_section), 8);
		for (index = 0; index < section_count; index++) {
			file->sections[index].file = file;
			file->sections[index].index = (uint32_t)index;
			file->sections[index].section = zc_obj_section_at(object, (uint32_t)index);
		}
	}

	/* One slot for each symbol of the object; the resolution fills them (slot 0 stays NULL). */
	file->symbols = zc_arena_alloc(&ctx->arena, object->symbols.count * sizeof(struct lk_symbol *), 8);

	/* Puts the file last in link order. */
	slot = zc_vec_push(&ctx->files);
	*slot = file;

	/* Succeeded: the file, now the last of the link. */
	return file;
}

/* Opens an archive from its bytes and indexes the members' defined globals. */
static int
open_archive(
	struct lk_ctx *ctx,
	const char *path,
	const unsigned char *bytes,
	size_t size,
	int whole_archive)
{
	struct lk_archive *archive;
	struct lk_archive **slot;
	struct lk_archive_member *entry;
	const struct lk_ar_member *raw;
	struct zc_vec raw_members;
	struct zc_obj *object;
	const char *display_name;
	size_t index;
	int status;

	/* Reads the member headers; a damaged archive is reported by the reader. */
	zc_vec_init(&raw_members, sizeof(struct lk_ar_member));
	status = lk_ar_read(bytes, size, path, &ctx->arena, &raw_members, ctx->diag);
	if (status != 0) {
		zc_vec_free(&raw_members);
		return -1;
	}

	/* The archive is a part of the link at once, so a failure below still frees what it holds. */
	archive = zc_arena_alloc(&ctx->arena, sizeof(*archive), 8);
	archive->path = zc_arena_strndup(&ctx->arena, path, strlen(path));
	archive->member_count = raw_members.count;
	archive->members = zc_arena_alloc(&ctx->arena, raw_members.count * sizeof(struct lk_archive_member), 8);
	zc_hash_init(&archive->index);
	slot = zc_vec_push(&ctx->archives);
	*slot = archive;

	/* The new archive may hold a name that is wanted, so the archives have to be searched again. */
	ctx->archives_searched = 0;

	/* Reads each ELF member into an object and indexes the names it defines. */
	for (index = 0; index < raw_members.count; index++) {
		raw = zc_vec_at(&raw_members, index);
		display_name = member_display_name(ctx, path, raw->name);
		entry = &archive->members[index];
		entry->name = display_name;

		/* A member that is not ELF (a text file kept in the archive) is skipped. */
		if (is_elf(raw->data, raw->size) == 0)
			continue;

		/* Reads the member; the reader reports a damaged one. */
		object = zc_xmalloc(sizeof(*object));
		zc_obj_init(object, NULL);
		status = zc_elf_read(raw->data, raw->size, display_name, ctx->target, object, ctx->diag);
		if (status != 0) {
			zc_obj_free(object);
			free(object);
			zc_vec_free(&raw_members);
			return -1;
		}

		/* Only relocatable members can be linked in. */
		if (object->elf_type != ZC_ET_REL) {
			zc_error(ctx->diag, NULL, "%s: the archive member is not a relocatable object", display_name);
			zc_obj_free(object);
			free(object);
			zc_vec_free(&raw_members);
			return -1;
		}
		entry->object = object;

		/* Records the names the member defines. */
		status = index_member(ctx, archive, index);
		if (status != 0) {
			zc_vec_free(&raw_members);
			return -1;
		}
	}

	/* The members were copied into objects, so the raw list can go. */
	zc_vec_free(&raw_members);

	/* An archive read whole puts every member that is an object in the link now, in archive order, wanted or not. */
	if (whole_archive != 0) {
		for (index = 0; index < archive->member_count; index++) {
			if (archive->members[index].object == NULL)
				continue;
			status = lk_load_archive_member(ctx, archive, index);
			if (status != 0)
				return -1;
		}
	}

	/* Succeeded: the archive is indexed, and its members are loaded when a symbol needs them. */
	return 0;
}

/* Adds the member's defined globals to archive->index. */
static int
index_member(
	struct lk_ctx *ctx,
	struct lk_archive *archive,
	size_t member)
{
	const struct zc_obj_symbol *symbol;
	const struct zc_obj *object;
	const char *name;
	size_t length;
	size_t index;
	void *known;

	/* Walks the member's symbols after the null symbol. */
	object = archive->members[member].object;
	for (index = 1; index < object->symbols.count; index++) {
		symbol = zc_vec_at(&object->symbols, index);

		/* Only a defined global or weak name can satisfy a reference from another file; COMMON counts as a definition. */
		if (symbol->binding != ZC_STB_GLOBAL && symbol->binding != ZC_STB_WEAK)
			continue;
		if (symbol->section == ZC_OBJ_UNDEF)
			continue;

		/* The first member that defines a name is the one a reference loads. */
		length = strlen(symbol->name);
		known = zc_hash_get(&archive->index, symbol->name, length);
		if (known != NULL)
			continue;

		/* The key is copied into the arena, since the object's names go away with the object. */
		name = zc_arena_strndup(&ctx->arena, symbol->name, length);
		zc_hash_put(&archive->index, name, length, (void *)(size_t)(member + 1U));
	}

	/* Succeeded: the member's names are in the index. */
	return 0;
}

/* "lib.a(m.o)" in the arena. */
static const char *
member_display_name(
	struct lk_ctx *ctx,
	const char *archive_path,
	const char *member_name)
{
	char *text;
	size_t path_length;
	size_t name_length;

	/* The archive's path, then the member's name in parentheses. */
	path_length = strlen(archive_path);
	name_length = strlen(member_name);
	text = zc_arena_alloc(&ctx->arena, path_length + name_length + 3U, 1);
	memcpy(text, archive_path, path_length);
	text[path_length] = '(';
	memcpy(text + path_length + 1U, member_name, name_length);
	text[path_length + 1U + name_length] = ')';
	text[path_length + 2U + name_length] = '\0';

	/* Succeeded: the display name. */
	return text;
}

/* The target of an ELF file, or of the first ELF member of an archive; NULL when the file names none. */
static const struct zc_target *
file_target(
	const char *path)
{
	const struct zc_target *target;
	const struct lk_ar_member *member;
	struct zc_buf contents;
	struct zc_arena arena;
	struct zc_vec members;
	struct zc_diag quiet;
	size_t index;
	int status;

	/* A file that cannot be read names nothing; the link says why. */
	zc_buf_init(&contents);
	if (zc_file_read(path, &contents) != 0) {
		zc_buf_free(&contents);
		return NULL;
	}

	/* An archive is walked without messages, since the link reads it again and reports a damaged one. */
	target = NULL;
	if (is_archive(contents.data, contents.length) != 0) {
		zc_diag_init(&quiet, "ld", NULL);
		quiet.muted = 1;
		zc_arena_init(&arena, 0);
		zc_vec_init(&members, sizeof(struct lk_ar_member));
		status = lk_ar_read(contents.data, contents.length, path, &arena, &members, &quiet);
		for (index = 0; status == 0 && target == NULL && index < members.count; index++) {
			member = zc_vec_at(&members, index);
			target = elf_target(member->data, member->size);
		}
		zc_vec_free(&members);
		zc_arena_free(&arena);
	} else {
		target = elf_target(contents.data, contents.length);
	}

	/* The bytes are not kept. */
	zc_buf_free(&contents);
	return target;
}

/* The target of an ELF file's e_machine, or NULL. */
static const struct zc_target *
elf_target(
	const unsigned char *bytes,
	size_t size)
{
	uint16_t machine;

	/* The header must reach past e_machine. */
	if (is_elf(bytes, size) == 0 || size < LK_ELF_MACHINE_OFFSET + 2U)
		return NULL;

	/* e_machine in the file's byte order. */
	machine = (uint16_t)zc_get_endian(bytes + LK_ELF_MACHINE_OFFSET, 2, bytes[ZC_EI_DATA] == ZC_ELFDATA2MSB);
	return zc_target_for_machine(machine);
}

/* Tells whether bytes start with the ELF magic. */
static int
is_elf(
	const unsigned char *bytes,
	size_t size)
{
	/* The four magic bytes must be there. */
	if (size < LK_ELF_MAGIC_SIZE)
		return 0;

	/* 0x7f, 'E', 'L', 'F'. */
	if (bytes[0] != ZC_ELFMAG0)
		return 0;
	if (bytes[1] != ZC_ELFMAG1)
		return 0;
	if (bytes[2] != ZC_ELFMAG2)
		return 0;
	if (bytes[3] != ZC_ELFMAG3)
		return 0;

	/* The file starts like an ELF file. */
	return 1;
}

/* Tells whether bytes start with the archive magic. */
static int
is_archive(
	const unsigned char *bytes,
	size_t size)
{
	int different;

	/* The eight magic bytes must be there. */
	if (size < LK_ARCHIVE_MAGIC_SIZE)
		return 0;

	/* "!<arch>\n". */
	different = memcmp(bytes, LK_ARCHIVE_MAGIC, LK_ARCHIVE_MAGIC_SIZE);
	if (different != 0)
		return 0;

	/* The file starts like an archive. */
	return 1;
}
