/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The assembler: statements, directives, expressions, symbols and fixups
 * over an ELF relocatable object, with each CPU's instruction syntax and
 * encoding behind struct as_target_ops.
 *
 * The syntax is the one the compiler writes and the tree's .S files use
 * (AT&T for x86_64).  A CPU whose instructions have a short and a long form
 * (struct as_target_ops.may_relax) asks the core to choose between them with
 * as_relax_item: the core assembles the text in several passes until the
 * choices stop changing, starting with every instruction short and only
 * ever making one longer; the pass that changes nothing is kept as the
 * object unless it has something to say.  x86_64 asks for it for jmp and the
 * conditional jumps of its 64-bit code, and i386 for those and for some
 * immediates.  The other CPUs, whose instructions have a fixed size, assemble
 * in one pass, as x86_64 does for a compiler text that keeps the near
 * branches.
 * The part after "Internal to the assembler" is shared by the as_*.c files
 * and the CPU encoders.
 */

#ifndef ZCC_AS_AS_H
#define ZCC_AS_AS_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"

/*
 * One operand expression after parsing: symbol plus constant, a constant, or a
 * symbol difference.
 */
struct as_expr {
	uint32_t symbol;		/* the assembler's symbol id (1-based, as_symbol_lookup), or 0; temporaries never reach zc_obj */
	uint32_t minus_symbol;		/* symbol subtracted (A - B), or 0 */
	int64_t value;
	int is_constant;		/* no symbols remain */
	unsigned modifier;		/* target modifier such as @PLT, @GOTPCREL, :lo12:, %pcrel_hi; 0 none */
	int layout_constant;		/* is_constant, and the value is a distance between two labels of one section, worked out when the expression was read: it depends on how long the instructions before it were made */
	int layout_varies;		/* layout_constant, and something whose length the layout decides may lie between the labels, so the value may change from one pass to the next */
};

/*
 * A fixup the encoder asks for: patch size bytes at offset of the current
 * section, or emit a relocation.
 */
struct as_fixup {
	uint64_t offset;		/* within the section */
	uint32_t reloc_type;		/* the machine's R_* number to emit if unresolved */
	struct as_expr expr;
	int pc_relative;
	unsigned size;
	unsigned flags;			/* AS_FIXUP_KEEP_SYMBOL, AS_FIXUP_DATA, AS_FIXUP_DIFFERENCE, AS_FIXUP_FOLD_ONLY, AS_FIXUP_UNSIGNED, AS_FIXUP_FOLLOWED */
};

/* A temporary target stays a local symbol (riscv64 %pcrel_lo). */
#define AS_FIXUP_KEEP_SYMBOL	1U

/* The fixup is the value of a data directive; a value known at the end of assembly is written as a data constant, whatever type the target chose for the relocation. */
#define AS_FIXUP_DATA		2U

/* The field holds the difference A - B itself (the PowerPC REL16 family); when the difference folds to a constant, the target gets it as a constant even though the fixup is PC-relative. */
#define AS_FIXUP_DIFFERENCE	4U

/* The field of an instruction can only hold a number: the expression must fold to a constant by the end of the assembly (a difference of two labels of one section), and is an error when it stays a symbol or crosses sections; the assembler never leaves it to the linker. */
#define AS_FIXUP_FOLD_ONLY	8U

/* The field holds an unsigned number (the selector of an x86 far pointer): a constant below 0 or above what its bytes hold is an error, even where the relocation type would take a negative value. */
#define AS_FIXUP_UNSIGNED	16U

/* The fixup names an instruction that has not been written yet (arm64 .tlsdesccall): the target clears the flag when it writes one at the fixup's place, and a fixup that still has it at the end of assembly is an error. */
#define AS_FIXUP_FOLLOWED	32U

struct as_block;			/* a text block being recorded (as_macro.c) */
struct as_ctx;				/* assembler state: object, current section, symbols, diag */
struct as_lexer;			/* line tokenizer */

/*
 * The interface each CPU's assembler part implements: instructions, fixup
 * application, modifiers, directives, data relocations and code padding.
 */
struct as_target_ops {
	const struct zc_target *target;
	const char *comment_chars;	/* "#" for x86_64 and riscv64, "//" for arm64; as_strip_comment knows the others each accepts */
	/* Parses and encodes one instruction line (mnemonic already read). Appends bytes and fixups. 0, or -1 after a diagnostic. */
	int (*instruction)(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
	/* Patches a fixup that resolved inside the object (same section, PC-relative), or checks range. 0 patched, 1 keep it as a relocation anyway (arm64 ADR_PREL_PG_HI21, riscv64 %pcrel_hi), or -1 after a diagnostic. */
	int (*apply_fixup)(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
	/* Parses a target modifier after '@' or around an expression; 0 when the name is unknown. */
	unsigned (*modifier)(const char *name);
	/* Handles a target directive; 1 handled, 0 not a directive of this target, -1 error (diagnosed). */
	int (*directive)(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
	/* The relocation for a data directive of `size` bytes, absolute or PC-relative, with an optional modifier; 0 when none exists. */
	uint32_t (*data_reloc)(unsigned size, int pc_relative, unsigned modifier);
	/* Fills `size` bytes of padding in an executable section with no-ops; -1 when size cannot be filled. */
	int (*fill_code)(unsigned char *out, size_t size);
	/* 1 when instructions of this CPU choose between a short and a long form through as_relax_item, so that the core assembles in passes; 0 (or an initializer that stops before this field) for one pass. */
	int may_relax;
	/* Like fill_code, but sees the assembly (the CPU's mode, for example); when not NULL it is used instead of fill_code. */
	int (*fill_code_at)(struct as_ctx *ctx, unsigned char *out, size_t size);
	/* Returns 1 when a relocation of type requires its target symbol to have type STT_TLS, 0 otherwise. */
	int (*is_tls_reloc)(uint32_t type);
};

/*
 * What a relax item is: an instruction whose length is chosen after the
 * layout is known.
 */
#define AS_RELAX_BRANCH8 1U	/* short form when target - (start + short_length) is an int8 and the target is a local definition of the same section */
#define AS_RELAX_IMM8 2U	/* short form when the expression ends up a constant that is an int8 */

/*
 * The question an instruction asks as_relax_item.
 */
struct as_relax_request {
	unsigned kind;			/* AS_RELAX_BRANCH8 or AS_RELAX_IMM8 */
	struct as_expr expr;		/* the target of the branch, or the immediate */
	unsigned short_length;		/* the length of the short form of the instruction (AS_RELAX_BRANCH8) */
	unsigned long_length;		/* the length of the long form, or 0: the check of a pass then does not count the bytes a branch made long puts between another branch and its target */
};

/*
 * Tells whether this relax item is written in its short form in this pass:
 * 1 for the short form, 0 for the long one.
 *
 * The instruction asks with as_offset still at its first byte, then writes
 * the form it was told.  Only a CPU with may_relax calls it; any other call
 * is an internal error.  The answer for the first pass is "short"; later
 * passes use what the earlier ones found, and an item once long stays long.
 * After the first error of a pass every answer of that pass is "long".
 */
int as_relax_item(struct as_ctx *ctx, const struct as_relax_request *request);

/*
 * Returns the assembler part of arch, or NULL when the tools have none.
 */
const struct as_target_ops *as_target_ops_for(enum zc_arch arch);

/*
 * Assembles a source text for target into obj.
 *
 * Line markers "# line "file"" set the positions of later messages.  The
 * text is untrusted: every error is diagnosed and assembly goes on to the
 * end.  Returns 0, or -1 when errors were reported.
 */
int as_assemble(const char *source_name, const char *text, size_t length, const struct zc_target *target, struct zc_obj *obj, struct zc_diag *diag);

/*
 * Assembles like as_assemble, and lets .include and .incbin look for their
 * files in the include_dir_count directories of include_dirs (in order) after
 * the current directory.  The directories are borrowed for the call.
 */
int as_assemble_with_paths(const char *source_name, const char *text, size_t length, const struct zc_target *target, const char *const *include_dirs, size_t include_dir_count, struct zc_obj *obj, struct zc_diag *diag);

/*
 * What the compiler asks of the assembly of its text (text_flags of
 * as_assemble_compiled).  All zero is the default, which the as program uses.
 */
#define AS_TEXT_NEAR_BRANCHES	1U	/* one pass, every branch near, as for a CPU without may_relax */
#define AS_TEXT_NO_COMPRESSED	2U	/* riscv64: the architecture has no compressed instruction: the text may not turn them on, and code is aligned to 4 */
#define AS_TEXT_COMPRESS	4U	/* riscv64: compress eligible instructions into 16-bit RV64C encodings */

/*
 * Assembles like as_assemble_with_paths the text the compiler wrote.  With
 * AS_TEXT_NEAR_BRANCHES the text is assembled in one pass, so that every
 * branch takes its near form; the compiler asks for it on x86_64 when the
 * pass that shortens the branches is off.  With AS_TEXT_NO_COMPRESSED the
 * riscv64 text may not use compressed instructions.  With AS_TEXT_COMPRESS
 * the riscv64 assembler compresses eligible instructions.
 */
int as_assemble_compiled(const char *source_name, const char *text, size_t length, const struct zc_target *target, const char *const *include_dirs, size_t include_dir_count, unsigned text_flags, struct zc_obj *obj, struct zc_diag *diag);

/*
 * The switches of the assembler: the options that name no file and no
 * target, which the as program and the compiler driver (-Wa, and
 * -Xassembler) both read.  All zero is the default.
 */
struct as_switches {
	int warnings_suppressed;	/* -W or --no-warn, and no later --warn or --fatal-warnings */
	int fatal_warnings;		/* --fatal-warnings, and no later --warn */
	int verbose;			/* -v: write the version line, then assemble */
	int identity;			/* --version: print the name, the version and the target, and stop */
	int wants_32;			/* --32: the target must be i386 */
	int wants_64;			/* --64: the target must be x86_64 */
};

/*
 * Reads one word of the command line as a switch: 1 when it is one, or 0
 * when it is not, with switches unchanged.
 */
int as_read_switch(struct as_switches *switches, const char *word);

/*
 * Checks the switches against the target (NULL when none is known): 0, or -1
 * after a diagnostic.
 */
int as_check_switches(const struct as_switches *switches, const struct zc_target *target, struct zc_diag *diag);

/*
 * Token kinds of a statement's text.
 */
enum as_token_kind {
	AS_TOK_END,		/* end of the statement */
	AS_TOK_NAME,
	AS_TOK_NUMBER,
	AS_TOK_LOCAL_REF,	/* "1b", "2f" */
	AS_TOK_STRING,
	AS_TOK_PUNCT
};

/* Two-character punctuators, as values of as_token.punct beyond single characters. */
#define AS_PUNCT_SHL	256	/* << */
#define AS_PUNCT_SHR	257	/* >> */
#define AS_PUNCT_EQ	258	/* == */
#define AS_PUNCT_NE	259	/* != and <> */
#define AS_PUNCT_LE	260	/* <= */
#define AS_PUNCT_GE	261	/* >= */
#define AS_PUNCT_LAND	262	/* && */
#define AS_PUNCT_LOR	263	/* || */

/*
 * One token of a statement.
 */
struct as_token {
	enum as_token_kind kind;
	const char *text;		/* points into the statement text; not terminated */
	size_t length;
	uint64_t number;		/* NUMBER, and the label number of LOCAL_REF */
	int forward;			/* LOCAL_REF: 1 for 'f', 0 for 'b' */
	int punct;			/* PUNCT: the character, or AS_PUNCT_* */
	char *string;			/* STRING: decoded bytes, malloc'd by the lexer, freed at the next token */
	size_t string_length;
};

/*
 * A cursor over one statement.
 */
struct as_lexer {
	const char *text;
	size_t length;
	size_t position;
	struct zc_loc loc;		/* line of the statement; column is updated per token */
	struct as_token peeked;
	int has_peeked;
	struct zc_diag *diag;
	char *string_buffer;		/* the last decoded string */
};


/*
 * Starts a cursor over one statement of length bytes at text.
 */
void as_lex_init(struct as_lexer *lex, const char *text, size_t length, const struct zc_loc *loc, struct zc_diag *diag);

/*
 * Frees the string a cursor decoded last.
 */
void as_lex_free(struct as_lexer *lex);

/*
 * 0, or -1 after a diagnostic (bad number, bad escape).
 */
int as_lex_next(struct as_lexer *lex, struct as_token *token);

/*
 * Reads the next token without consuming it: 0, or -1 after a diagnostic.
 */
int as_lex_peek(struct as_lexer *lex, struct as_token *token);

/*
 * 1 and consumes when the next token is that punctuator.
 */
int as_lex_accept(struct as_lexer *lex, int punct);

/*
 * 1 when only AS_TOK_END remains.
 */
int as_lex_at_end(struct as_lexer *lex);

/*
 * Services the core gives to the CPU's instruction and directive callbacks.
 */

/*
 * Returns the diagnostic sink of the assembly.
 */
struct zc_diag *as_diag(struct as_ctx *ctx);

/*
 * Returns the location of the current statement.
 */
const struct zc_loc *as_location(const struct as_ctx *ctx);

/*
 * Returns the target being assembled for.
 */
const struct zc_target *as_target(const struct as_ctx *ctx);

/*
 * Returns the AS_TEXT_* flags of the assembly.
 */
unsigned as_text_flags(const struct as_ctx *ctx);

/*
 * 0, or -1 after a diagnostic.
 */
int as_parse_expr(struct as_ctx *ctx, struct as_lexer *lex, struct as_expr *expr);

/*
 * Appends size bytes to the current section.
 */
void as_emit_bytes(struct as_ctx *ctx, const unsigned char *bytes, size_t size);

/*
 * Current section offset.
 */
uint64_t as_offset(const struct as_ctx *ctx);

/*
 * Fixup->offset is a section offset.
 */
void as_add_fixup(struct as_ctx *ctx, const struct as_fixup *fixup);

/*
 * Zc_obj section index.
 */
uint32_t as_current_section(const struct as_ctx *ctx);

/*
 * Asks for a word of a literal pool of the current section and returns the
 * assembler symbol id of the label that will name it.
 *
 * The word is size bytes holding the value of expr.  The label is defined
 * when the pool is written, which is at the next as_literal_flush of the
 * section or at the end of the assembly.  An entry of the same size and
 * value that is not written yet is shared.
 */
uint32_t as_literal_add(struct as_ctx *ctx, const struct as_expr *expr, unsigned size);

/*
 * Writes the words asked for in the current section so far at the current
 * offset (the directives .ltorg and .pool).
 */
void as_literal_flush(struct as_ctx *ctx);

/*
 * Assembler symbol id (>= 1), created undefined when new.
 */
uint32_t as_symbol_lookup(struct as_ctx *ctx, const char *name, size_t length);

/*
 * Defines at the current location; -1 when already defined.
 */
int as_symbol_define_here(struct as_ctx *ctx, uint32_t symbol);

/*
 * Notes an item of the current section whose length the layout may decide: a
 * relax item, an alignment, .org, and an instruction or a space directive
 * whose size comes from a distance that varies.  Two labels of a section
 * with none of them between are a fixed distance apart.
 */
void as_note_varying(struct as_ctx *ctx);

/*
 * Returns how many items of varying length section has had so far.
 */
size_t as_varying_count(const struct as_ctx *ctx, uint32_t section);

/*
 * Gives the symbol the value of .set, .equ or =; -1 when it cannot be set.
 */
int as_symbol_assign(struct as_ctx *ctx, uint32_t symbol, const struct as_expr *expr);

/*
 * Target state such as riscv64 rvc/relax.
 */
void as_set_flag(struct as_ctx *ctx, unsigned flag, int value);

/*
 * Returns a target flag set with as_set_flag: 1 or 0.
 */
int as_get_flag(const struct as_ctx *ctx, unsigned flag);

/*
 * Target integer state, slot < AS_TARGET_STATE_SLOTS; 0 initially.
 */
int64_t as_get_state(const struct as_ctx *ctx, unsigned slot);

/*
 * Sets a target integer state slot (slot < AS_TARGET_STATE_SLOTS).
 */
void as_set_state(struct as_ctx *ctx, unsigned slot, int64_t value);

/* Assembles with an explicit operation table (tests use a toy table). */
int as_assemble_ops(const char *source_name, const char *text, size_t length, const struct zc_target *target, const struct as_target_ops *ops, struct zc_obj *obj, struct zc_diag *diag);

/*
 * Carries out one core directive (name without the leading '.').
 *
 * Returns 1 when handled, or -1 after a diagnostic; an unknown directive
 * is the error "unknown directive".
 */
int as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);

/*
 * Finishes an assembly: resolves every fixup, .size and .set, and writes
 * the symbols and relocations into the object: 0, or -1 after diagnostics.
 */
int as_finish(struct as_ctx *ctx);

/*
 * Runs the as program: the command line as main receives it, the exit
 * status as main returns it (0, 1 for an assembly or I/O error, 2 for a
 * usage error).
 */
int as_main(int argc, char **argv);

/*
 * Internal to the assembler.
 */

/*
 * The assembler's view of one symbol.
 */
struct as_symbol {
	const char *name;		/* interned; the internal name for numeric-label instances */
	int defined;
	uint32_t section;		/* zc_obj section, ZC_OBJ_ABS, ZC_OBJ_UNDEF, ZC_OBJ_COMMON */
	uint64_t value;			/* section offset, absolute value, or COMMON alignment */
	uint64_t size;
	unsigned char binding;		/* ZC_STB_LOCAL until .globl / .weak */
	unsigned char type;		/* ZC_STT_NOTYPE until .type */
	unsigned char visibility;	/* ZC_STV_DEFAULT until .hidden etc. */
	int binding_explicit;		/* .globl, .weak or .local seen */
	int temporary;			/* .L names, numeric labels, '.': never in .symtab */
	int referenced;			/* used by an expression */
	int keep;			/* a relocation needs this temporary as a symbol (AS_FIXUP_KEEP_SYMBOL) */
	int offset_used;		/* a fixup names it with an offset, or in a difference, so its relocation may have an addend */
	int has_size_expr;
	struct as_expr size_expr;	/* .size, evaluated at the end */
	int equated;			/* .set / = to a non-constant expression */
	int assigned;			/* the value came from .set, .equ or =, so another may replace it */
	int used_before_set;		/* an expression used it before its first .set, .equ or = */
	struct as_expr equ_expr;
	uint32_t obj_index;		/* zc_obj symbol index once written, else 0 */
	struct zc_loc defined_at;
	unsigned char other;		/* st_other bits above the visibility, set by a target directive; 0 otherwise */
	int layout_constant;		/* an absolute symbol set to a distance between two labels (as_expr.layout_constant) */
	int layout_varies;		/* that distance may change between passes (as_expr.layout_varies) */
	size_t varying_before;		/* a label: how many items of varying length its section had before it */
};

/*
 * A fixup with the section and the place it was written.
 */
struct as_pending_fixup {
	uint32_t section;
	struct as_fixup fixup;
	struct zc_loc loc;
};

/*
 * A numeric local label's definitions so far.
 */
struct as_numeric_label {
	uint64_t number;
	uint32_t count;			/* definitions seen */
	struct zc_vec instances;	/* uint32_t symbol ids, index k = instance k (reserved forward ones too) */
};

/*
 * What the passes of an assembly remember about one relax item: its kind
 * and whether it is long.  The items of all passes are numbered by the order
 * the instructions ask for them, which is the same in every pass.
 */
struct as_relax_item_state {
	unsigned kind;			/* AS_RELAX_* of the request that made it */
	int long_form;			/* 1 once the short form was found not to reach; never goes back */
};

/*
 * The choices of the passes of one assembly of a CPU with may_relax; it
 * lives for the whole assembly, through every pass.
 */
struct as_relax_state {
	struct zc_vec items;		/* struct as_relax_item_state */
	int items_known;		/* 1 once the first pass has numbered the items */
	int changed;			/* 1 when the check at the end of the pass made an item long */
	int had_errors;			/* 1 once a pass met an error: a statement that failed asked for no items, so the numbering of later passes may differ */
};

/*
 * One question asked in the pass being run, kept for the check at its end,
 * when the symbols have their places.
 */
struct as_relax_seen {
	struct as_relax_request request;
	uint32_t section;
	uint64_t start;			/* the section offset the instruction begins at */
	struct zc_loc loc;
	unsigned growth;		/* the bytes the check of this pass found the instruction gains when made long; 0 otherwise */
	size_t previous;		/* 1 + the index of the question before this one in the same section, or 0; set by the check */
	size_t next;			/* 1 + the index of the question after this one in the same section, or 0; set by the check */
};

/*
 * One word of a literal pool: a value an instruction loads from memory near
 * itself, kept until the pool is written into its section.
 */
struct as_literal {
	uint32_t section;		/* the section whose pool holds the word */
	unsigned size;			/* the width of the word in bytes */
	struct as_expr expr;		/* the value the word holds */
	uint32_t symbol;		/* the label that names the word, defined when it is written */
	struct zc_loc loc;		/* the instruction that asked for it, for the messages */
	int emitted;			/* 1 once the word is in the section */
};

/*
 * A place where an executable section changes between instructions and data,
 * written to the object as a mapping symbol ($x or $d); it lives for one
 * assembly.
 */
struct as_code_map {
	uint32_t section;		/* zc_obj section */
	uint64_t offset;		/* the offset the instructions or the data begin at */
	int is_code;			/* 1 for instructions ($x), 0 for data ($d) */
};

#define AS_SECTION_STACK_MAX 16

/* Integer state slots a target may keep across statements (riscv64: .option push depth, label counters). */
#define AS_TARGET_STATE_SLOTS 8

/*
 * The whole assembler state for one source: object, sections, symbols, fixups
 * and target state. It lives for one assembly.
 */
struct as_ctx {
	const struct zc_target *target;
	const struct as_target_ops *ops;
	struct zc_obj *obj;
	struct zc_diag *diag;
	struct zc_intern names;
	struct zc_vec symbols;		/* struct as_symbol; id = index + 1 */
	struct zc_hash symbol_index;	/* name -> id cast to void * */
	struct zc_vec numeric_labels;	/* struct as_numeric_label */
	struct zc_vec fixups;		/* struct as_pending_fixup, in the order written */
	uint32_t current;		/* zc_obj section */
	uint32_t previous;		/* for .previous */
	uint32_t section_stack[AS_SECTION_STACK_MAX];
	unsigned section_depth;
	uint32_t *section_symbols;	/* zc_obj section -> its STT_SECTION symbol, filled at the end */
	struct zc_loc loc;		/* current statement */
	const char *file_symbol;	/* .file name, or NULL */
	unsigned flags;			/* as_set_flag bits */
	int64_t target_state[AS_TARGET_STATE_SLOTS];	/* as_set_state values, all 0 at the start */
	unsigned expr_depth;		/* the parentheses open in the expression being read */
	const char *const *include_dirs;	/* the directories .include and .incbin search after the current directory, borrowed for the assembly; NULL for none */
	size_t include_dir_count;	/* the number of include_dirs */
	unsigned include_depth;		/* the .include files open, nested */
	struct as_relax_state *relax;	/* the choices of the passes, or NULL when the CPU assembles in one pass */
	size_t relax_cursor;		/* the number of relax items asked for so far in this pass */
	struct zc_vec relax_seen;	/* struct as_relax_seen, in the order asked */
	struct zc_vec varying;		/* size_t per zc_obj section: the items of varying length written to it so far */
	unsigned long errors_before;	/* the diagnostic's error count when this pass began */
	int relax_error_seen;		/* 1 once an item was asked for after the first error of this pass */
	size_t relax_error_cursor;	/* the number of items asked for before that error: the items from here on may be numbered wrongly in this pass */
	struct zc_vec macros;		/* struct as_macro (as_macro.c); id = index + 1 */
	struct zc_hash macro_index;	/* name -> id cast to void * */
	struct as_block *block;		/* the .macro, .rept, .irp or .irpc being recorded, or NULL */
	unsigned expansion_depth;	/* the expansions being run, nested */
	unsigned long noted_errors;	/* the error count at the last "in the expansion of macro" note, so that an error is noted once */
	unsigned long macro_count;	/* the macro expansions so far, for \@ */
	int exit_macro;			/* .exitm seen: the rest of the macro's expansion is skipped */
	struct zc_vec conds;		/* struct as_cond (as_macro.c): the open .if, innermost last */
	int print_seen;			/* 1 once a muted trial pass met .print, which only the real pass writes */
	struct zc_vec literals;		/* struct as_literal, in the order asked: the pool words of the whole assembly */
	unsigned text_flags;		/* AS_TEXT_* */
	int writing_code;		/* 1 while the bytes written are instructions: an instruction or no-op padding */
	struct zc_vec code_maps;	/* struct as_code_map, in the order written (riscv64 only) */
	struct zc_vec code_map_state;	/* int per zc_obj section: 0 nothing written yet, 1 instructions last, 2 data last */
};

/*
 * Writes every pool word that is still waiting, each at the end of its
 * section; the pools of the sections are written in the order their first
 * words were asked for.
 */
void as_literal_flush_all(struct as_ctx *ctx);

/*
 * Processes the statements of one line, split at ';': 0, or -1 when one of
 * them failed.
 */
int as_split_statements(struct as_ctx *ctx, const char *line, size_t length);

/*
 * Assembles the text of an included source file in the current assembly state:
 * 0, or -1 when some statement failed.
 */
int as_include_text(struct as_ctx *ctx, const char *source_name, const char *text, size_t length);

/*
 * The text blocks (as_macro.c): .macro, .rept, .irp and .irpc with their
 * ends, .exitm and .purgem.  as_macro_init and as_macro_free_all start and
 * end the tables of an assembly; as_macro_finish reports a block left open
 * at the end of the source.
 */
void as_macro_init(struct as_ctx *ctx);
void as_macro_free_all(struct as_ctx *ctx);
void as_macro_finish(struct as_ctx *ctx);

/*
 * Takes a statement into the block being recorded: 1 when a block is open
 * (the statement was taken), 0 when none is, -1 after a diagnostic.
 */
int as_macro_record(struct as_ctx *ctx, const char *text, size_t length);

/*
 * Carries out a block directive (name without the dot) whose operands are
 * the length bytes at text: 1 handled, 0 not a block directive, -1 after a
 * diagnostic.
 */
int as_macro_directive(struct as_ctx *ctx, const char *name, const char *text, size_t length);

/*
 * Expands the macro called name with the operands at text: 1 expanded, 0
 * no such macro, -1 after a diagnostic.
 */
int as_macro_call(struct as_ctx *ctx, const char *name, size_t name_length, const char *text, size_t length);

/*
 * Passes over a statement that an .if made false, carrying out only the
 * conditional directives: 1 when the statement was taken (skipped or
 * carried out), 0 when statements are being assembled, -1 after a
 * diagnostic.
 */
int as_cond_skip(struct as_ctx *ctx, const char *text, size_t length);

/*
 * Ends a trial pass of a CPU with may_relax: asks every relax item asked for
 * in the pass whether its short form reaches in the layout the pass made,
 * grown by the branches that are made long, and makes the ones that do not
 * long (state.changed tells that some did).
 */
void as_relax_check(struct as_ctx *ctx);

#endif
