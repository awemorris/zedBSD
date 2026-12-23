/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The OpenMP directives of the C front end: reading a directive and its
 * clauses from a pragma line, the construct's scope and shadows, the
 * implicit binding of names inside constructs, the symbol sets and the
 * dump.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"

/*
 * The clauses by name, as the reader tells them apart.  A clause of the
 * kind OMP_CL_UNSUPPORTED is one the specification has and this front end
 * does not read yet.
 */
enum omp_clause_id {
	OMP_CL_IF, OMP_CL_NUM_THREADS, OMP_CL_DEFAULT, OMP_CL_PRIVATE, OMP_CL_FIRSTPRIVATE,
	OMP_CL_LASTPRIVATE, OMP_CL_SHARED, OMP_CL_REDUCTION, OMP_CL_PROC_BIND, OMP_CL_SCHEDULE,
	OMP_CL_NOWAIT, OMP_CL_ORDER, OMP_CL_FILTER, OMP_CL_HINT, OMP_CL_SEQ_CST, OMP_CL_ACQ_REL,
	OMP_CL_RELEASE, OMP_CL_ACQUIRE, OMP_CL_RELAXED, OMP_CL_READ, OMP_CL_WRITE, OMP_CL_UPDATE,
	OMP_CL_CAPTURE, OMP_CL_ATOMIC_DEFAULT_MEM_ORDER, OMP_CL_UNSUPPORTED
};

/*
 * One clause name of the table below.
 */
struct omp_clause_name {
	const char *name;
	enum omp_clause_id id;
};

/*
 * One directive name of the supported set: the words it is written with,
 * the construct it makes and the clauses it accepts.
 */
struct omp_directive {
	const char *first;		/* the first word */
	const char *second;		/* the second word of a combined name, or NULL */
	const char *written;		/* the name as written, for the diagnostics */
	enum fe_omp_kind kind;
	int master_spelling;		/* the deprecated spelling of masked */
	int has_statement;		/* an associated statement follows */
	int includes_parallel;		/* the if clause may take the parallel modifier */
	const char *const *clauses_a;	/* the accepted clause names, NULL ended */
	const char *const *clauses_b;	/* a second list of a combined name, or NULL */
};

/*
 * The state of reading the clauses of one directive line.
 */
struct omp_reader {
	struct fe_ctx *ctx;
	struct fe_omp *omp;
	const struct omp_directive *directive;
	struct zc_vec clauses;		/* struct fe_omp_clause, in source order */
	unsigned long seen;		/* a bit per omp_clause_id read so far */
	int atomic_index;		/* the index in clauses of the atomic operation clause, or -1 */
	int atomic_plain;		/* the read, write or update clause read: that operation plus 1, or 0 */
	int atomic_capture;		/* the capture clause was read */
	int memory_order_seen;		/* a memory-order clause was read */
	int has_hint;			/* a hint clause was read */
	int hint_value;			/* its value: 0 or not 0 */
	struct zc_loc hint_loc;
};

/*
 * The clause names this front end knows, with the kind of each.
 */
static const struct omp_clause_name clause_names[] = {
	{"if", OMP_CL_IF},
	{"num_threads", OMP_CL_NUM_THREADS},
	{"default", OMP_CL_DEFAULT},
	{"private", OMP_CL_PRIVATE},
	{"firstprivate", OMP_CL_FIRSTPRIVATE},
	{"lastprivate", OMP_CL_LASTPRIVATE},
	{"shared", OMP_CL_SHARED},
	{"reduction", OMP_CL_REDUCTION},
	{"proc_bind", OMP_CL_PROC_BIND},
	{"schedule", OMP_CL_SCHEDULE},
	{"nowait", OMP_CL_NOWAIT},
	{"order", OMP_CL_ORDER},
	{"filter", OMP_CL_FILTER},
	{"hint", OMP_CL_HINT},
	{"seq_cst", OMP_CL_SEQ_CST},
	{"acq_rel", OMP_CL_ACQ_REL},
	{"release", OMP_CL_RELEASE},
	{"acquire", OMP_CL_ACQUIRE},
	{"relaxed", OMP_CL_RELAXED},
	{"read", OMP_CL_READ},
	{"write", OMP_CL_WRITE},
	{"update", OMP_CL_UPDATE},
	{"capture", OMP_CL_CAPTURE},
	{"atomic_default_mem_order", OMP_CL_ATOMIC_DEFAULT_MEM_ORDER},
	{"copyin", OMP_CL_UNSUPPORTED},
	{"allocate", OMP_CL_UNSUPPORTED},
	{"collapse", OMP_CL_UNSUPPORTED},
	{"ordered", OMP_CL_UNSUPPORTED},
	{"linear", OMP_CL_UNSUPPORTED},
	{"copyprivate", OMP_CL_UNSUPPORTED},
	{"compare", OMP_CL_UNSUPPORTED},
	{"fail", OMP_CL_UNSUPPORTED},
	{"weak", OMP_CL_UNSUPPORTED},
	{"dynamic_allocators", OMP_CL_UNSUPPORTED},
	{"reverse_offload", OMP_CL_UNSUPPORTED},
	{"unified_address", OMP_CL_UNSUPPORTED},
	{"unified_shared_memory", OMP_CL_UNSUPPORTED}
};

/*
 * The clauses each directive accepts, by the Clauses lines of its section
 * of [OMP52]: the names of a clause the front end does not read yet are in
 * the lists so that they are told apart from a clause the directive does
 * not take.
 */
static const char *const parallel_clauses[] = {"if", "num_threads", "default", "private", "firstprivate", "shared", "reduction", "proc_bind", "copyin", "allocate", NULL};
static const char *const for_clauses[] = {"private", "firstprivate", "lastprivate", "reduction", "schedule", "nowait", "order", "collapse", "ordered", "linear", "allocate", NULL};
static const char *const sections_clauses[] = {"private", "firstprivate", "lastprivate", "reduction", "nowait", "allocate", NULL};
static const char *const single_clauses[] = {"private", "firstprivate", "nowait", "copyprivate", "allocate", NULL};
static const char *const masked_clauses[] = {"filter", NULL};
static const char *const critical_clauses[] = {"hint", NULL};
static const char *const atomic_clauses[] = {"read", "write", "update", "capture", "seq_cst", "acq_rel", "release", "acquire", "relaxed", "hint", "compare", "fail", "weak", NULL};
static const char *const flush_clauses[] = {"seq_cst", "acq_rel", "release", "acquire", "relaxed", NULL};
static const char *const requires_clauses[] = {"atomic_default_mem_order", "dynamic_allocators", "reverse_offload", "unified_address", "unified_shared_memory", NULL};
static const char *const no_clauses[] = {NULL};

/*
 * The directive names of the supported set.
 *
 * Procedure referenced: [OMP52] 10.1 parallel, 11.5.1 for, 11.3 sections,
 * 11.1 single, 10.5 masked and master, 15.2 critical, 15.8.4 atomic,
 * 15.3.1 barrier, 15.8.5 flush, 8.2 requires, 17.3 the combined names.
 */
static const struct omp_directive directives[] = {
	{"parallel", NULL, "parallel", FE_OMP_PARALLEL, 0, 1, 1, parallel_clauses, NULL},
	{"parallel", "for", "parallel for", FE_OMP_PARALLEL_FOR, 0, 1, 1, parallel_clauses, for_clauses},
	{"parallel", "sections", "parallel sections", FE_OMP_PARALLEL_SECTIONS, 0, 1, 1, parallel_clauses, sections_clauses},
	{"parallel", "masked", "parallel masked", FE_OMP_PARALLEL_MASKED, 0, 1, 1, parallel_clauses, masked_clauses},
	{"parallel", "master", "parallel master", FE_OMP_PARALLEL_MASKED, 1, 1, 1, parallel_clauses, no_clauses},
	{"for", NULL, "for", FE_OMP_FOR, 0, 1, 0, for_clauses, NULL},
	{"sections", NULL, "sections", FE_OMP_SECTIONS, 0, 1, 0, sections_clauses, NULL},
	{"single", NULL, "single", FE_OMP_SINGLE, 0, 1, 0, single_clauses, NULL},
	{"masked", NULL, "masked", FE_OMP_MASKED, 0, 1, 0, masked_clauses, NULL},
	{"master", NULL, "master", FE_OMP_MASKED, 1, 1, 0, no_clauses, NULL},
	{"critical", NULL, "critical", FE_OMP_CRITICAL, 0, 1, 0, critical_clauses, NULL},
	{"atomic", NULL, "atomic", FE_OMP_ATOMIC, 0, 1, 0, atomic_clauses, NULL},
	{"barrier", NULL, "barrier", FE_OMP_BARRIER, 0, 0, 0, no_clauses, NULL},
	{"flush", NULL, "flush", FE_OMP_FLUSH, 0, 0, 0, flush_clauses, NULL},
	{"requires", NULL, "requires", FE_OMP_REQUIRES, 0, 0, 0, requires_clauses, NULL}
};

/*
 * The directive names of [OMP52] that the front end does not read yet
 * (the first word of the name), NULL ended.
 */
static const char *const unsupported_directives[] = {
	"allocate", "assume", "assumes", "begin", "cancel", "cancellation", "declare", "depobj",
	"dispatch", "distribute", "end", "error", "interop", "loop", "metadirective", "nothing",
	"ordered", "scan", "scope", "simd", "target", "task", "taskgroup", "taskloop", "taskwait",
	"taskyield", "teams", "threadprivate", "tile", "unroll", "workshare", NULL
};

/*
 * The spellings of the arguments of default, proc_bind and order, in the
 * order of their enumerators.
 */
static const char *const default_words[] = {"shared", "none", "private", "firstprivate", NULL};
static const char *const proc_bind_words[] = {"primary", "master", "close", "spread", NULL};
static const char *const order_words[] = {"concurrent", NULL};
static const char *const order_modifier_words[] = {"reproducible", "unconstrained", NULL};
static const char *const reduction_modifier_words[] = {"task", "inscan", NULL};
static const char *const combined_words[] = {"for", "sections", "masked", "master", NULL};
static const char *const masked_words[] = {"masked", "master", NULL};
static const char *const requires_order_words[] = {"seq_cst", "acq_rel", "relaxed", NULL};

/*
 * The names the dump writes: the kind of a construct, the place, the
 * arguments of the clauses.
 */
static const char *const kind_names[] = {
	"parallel", "for", "sections", "section", "single", "master", "masked", "critical", "atomic",
	"barrier", "flush", "parallel-for", "parallel-sections", "parallel-masked", "requires",
	"threadprivate", "ordered"
};
static const char *const place_names[] = {"substmt", "item", "body", "label", "file"};
static const char *const sched_names[] = {"static", "dynamic", "guided", "auto", "runtime", NULL};
static const char *const memory_order_names[] = {"none", "seq_cst", "acq_rel", "release", "acquire", "relaxed"};
static const char *const atomic_op_names[] = {"update", "read", "write", "capture", "capture-write"};
static const char *const reduction_names[] = {"+", "-", "*", "&", "|", "^", "&&", "||", "max", "min"};

static int token_is_name(const struct fe_token *token);
static const char *token_text(const struct fe_token *token);
static int token_is_punct_at(struct fe_ctx *ctx, unsigned distance, enum fe_punct punct);
static struct fe_pragma *first_unclaimed_omp(const struct fe_token *token);
static int pragma_is_section(const struct fe_pragma *pragma);
static int word_index(const char *const *words, const char *word);
static const struct omp_directive *read_directive_name(struct fe_ctx *ctx, enum fe_omp_place place);
static const struct omp_directive *find_directive(const char *first, const char *second);
static void read_directive_line(struct omp_reader *reader);
static int read_critical_name(struct omp_reader *reader);
static int read_clauses(struct omp_reader *reader);
static int read_clause(struct omp_reader *reader);
static int clause_is_accepted(const struct omp_reader *reader, const char *name);
static enum omp_clause_id clause_id_of(const char *name);
static int expect_open(struct fe_ctx *ctx);
static int expect_close(struct fe_ctx *ctx);
static void push_clause(struct omp_reader *reader, const struct fe_omp_clause *clause);
static struct fe_expr *read_expression(struct omp_reader *reader);
static int check_integer_argument(struct omp_reader *reader, struct fe_expr *expr, const char *name, int must_be_positive);
static int read_if_clause(struct omp_reader *reader, const struct zc_loc *loc);
static int read_integer_clause(struct omp_reader *reader, enum fe_omp_clause_kind kind, const char *name, const struct zc_loc *loc);
static int read_word_clause(struct omp_reader *reader, enum fe_omp_clause_kind kind, const char *name, const char *const *words, int first_value, const struct zc_loc *loc);
static int read_variable_clause(struct omp_reader *reader, enum fe_omp_clause_kind kind, const char *name, const struct zc_loc *loc);
static int read_variable_list(struct omp_reader *reader, struct fe_omp_clause *clause, int allow_section);
static int read_reduction_operator(struct omp_reader *reader, struct fe_omp_clause *clause);
static int read_schedule_clause(struct omp_reader *reader, const struct zc_loc *loc);
static int read_order_clause(struct omp_reader *reader, const struct zc_loc *loc);
static int read_nowait_clause(struct omp_reader *reader, const struct zc_loc *loc);
static int read_hint_clause(struct omp_reader *reader, const struct zc_loc *loc);
static int read_memory_order_clause(struct omp_reader *reader, enum omp_clause_id id, const char *name, const struct zc_loc *loc);
static int read_atomic_clause(struct omp_reader *reader, enum omp_clause_id id, const char *name, const struct zc_loc *loc);
static int read_requires_clause(struct omp_reader *reader, const struct zc_loc *loc);
static int read_flush_list(struct omp_reader *reader);
static void add_implicit_clauses(struct omp_reader *reader);
static void unknown_argument(struct fe_ctx *ctx, const struct fe_token *token, const char *clause);
static void read_associated_statement(struct fe_ctx *ctx, struct fe_omp *omp);
static void read_sections_body(struct fe_ctx *ctx, struct fe_omp *omp);
static struct fe_stmt *make_section(struct fe_ctx *ctx, struct fe_omp *sections, const struct zc_loc *loc);
static void dump_clause(const struct fe_omp_clause *clause, struct zc_buf *out);
static void dump_names(const struct fe_omp_clause *clause, struct zc_buf *out);
static struct fe_symbol *declare_shadow(struct fe_ctx *ctx, struct fe_omp *omp, struct fe_symbol *original, const struct zc_loc *loc);
static void declare_loop_shadow(struct fe_ctx *ctx, struct fe_omp *omp);
static int clause_privatizes(enum fe_omp_clause_kind kind);
static int clause_lists_symbol(const struct fe_omp *omp, const struct fe_symbol *symbol);
static int default_argument(const struct fe_omp *omp);
static struct fe_omp *outermost_unbound(struct fe_omp *innermost, const struct fe_omp *done, unsigned decl_depth);

/*
 * Tells whether the current token carries an unclaimed OpenMP pragma.
 */
int
fe_omp_pending(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	const struct fe_pragma *pragma;

	/* Without openmp no pragma line reaches the front end as a directive. */
	if (ctx->options->openmp == 0)
		return 0;

	/* Looks at the pragmas attached to the current token. */
	token = fe_peek(&ctx->lexer, 0);
	pragma = first_unclaimed_omp(token);
	if (pragma == NULL)
		return 0;

	/* Succeeded: a directive waits at the token. */
	return 1;
}

/*
 * Processes the first unclaimed OpenMP pragma of the current token at place.
 *
 * Reads the directive and its clauses from the tokens of the pragma line,
 * then the statement the directive is associated with inside the scope of
 * the construct, and runs the checking passes.
 *
 * Procedure referenced: [OMP52] 3.1 (the directive format: the directive
 * name, then clauses that may be separated by commas, ending at the end of
 * the line), 4.3 (the associated statement is a structured block).
 */
struct fe_stmt *
fe_omp_parse_pragma(
	struct fe_ctx *ctx,
	enum fe_omp_place place)
{
	struct omp_reader reader;
	struct fe_lexer_saved saved;
	struct fe_pragma *pragma;
	struct fe_omp *omp;
	struct fe_omp_clause *clauses;
	struct fe_stmt *stmt;
	const struct fe_token *token;
	const struct omp_directive *directive;
	unsigned long errors_before;
	unsigned count;
	unsigned index;
	int line_failed;

	/* The directive to read is the first one the entries have not processed. */
	token = fe_peek(&ctx->lexer, 0);
	pragma = first_unclaimed_omp(token);
	if (pragma == NULL)
		zc_internal_error(__FILE__, __LINE__, "no OpenMP pragma to read");

	/* The pragma is processed from here on, whatever the line says. */
	fe_pragma_claim(&ctx->lexer, pragma);
	errors_before = ctx->diag->error_count;

	/* The tokens of the line are read in place of the preprocessor's, so the clause expressions are parsed as C expressions. */
	fe_lexer_push_array(&ctx->lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);

	/* The directive name decides the kind and where the directive may stand. */
	directive = read_directive_name(ctx, place);
	if (directive == NULL) {
		fe_lexer_pop(&ctx->lexer, &saved);
		return NULL;
	}

	/* The construct is recorded in the arena. */
	omp = zc_arena_alloc(&ctx->arena, sizeof(*omp), 8);
	omp->kind = directive->kind;
	omp->loc = pragma->loc;
	omp->place = place;
	omp->master_spelling = directive->master_spelling;
	omp->parent = ctx->omp_innermost;

	/* The reader collects the clauses of the line. */
	reader.ctx = ctx;
	reader.omp = omp;
	reader.directive = directive;
	zc_vec_init(&reader.clauses, sizeof(struct fe_omp_clause));
	reader.seen = 0;
	reader.atomic_index = -1;
	reader.atomic_plain = 0;
	reader.atomic_capture = 0;
	reader.memory_order_seen = 0;
	reader.has_hint = 0;
	reader.hint_value = 0;
	reader.hint_loc = pragma->loc;

	/* Reads the name's argument, the clauses and what the directive implies. */
	read_directive_line(&reader);
	line_failed = 0;
	if (ctx->diag->error_count != errors_before)
		line_failed = 1;

	/* The clauses move into the arena, where the tree keeps them. */
	count = (unsigned)reader.clauses.count;
	if (count != 0) {
		clauses = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(*clauses), 8);
		for (index = 0; index < count; index++)
			clauses[index] = *(struct fe_omp_clause *)zc_vec_at(&reader.clauses, index);

		omp->clauses = clauses;
		omp->clause_count = count;
	}

	zc_vec_free(&reader.clauses);

	/* The rest of the line is dropped and the tokens of the program are read again. */
	fe_lexer_pop(&ctx->lexer, &saved);

	/* The requires directive makes no statement. */
	if (directive->kind == FE_OMP_REQUIRES)
		return NULL;

	/* The statement of the construct exists before its associated statement is read, so the constructs inside can name it. */
	stmt = fe_stmt_new(ctx, FE_S_OMP, &omp->loc);
	stmt->omp = omp;
	omp->stmt = stmt;

	/* Reads the associated statement and gives it to the statement of the construct as its body. */
	if (directive->has_statement != 0) {
		read_associated_statement(ctx, omp);
		stmt->body = omp->body;
	}

	/* The passes run only over a directive line that was read without an error. */
	if (line_failed == 0)
		fe_omp_finish(ctx, omp);

	/* Succeeded: the statement of the construct. */
	return stmt;
}

/*
 * Processes the unclaimed pragmas of the EOF token as at file scope.
 *
 * Each OpenMP directive is read by the rules of an external declaration's
 * place; a loop pragma is dropped with a warning, which fe_advance would
 * give but the end of the input is never consumed.
 */
void
fe_omp_eof_pragmas(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	struct fe_pragma *pragma;

	/* Without openmp no pragma is attached to the end of the input as a directive. */
	if (ctx->options->openmp == 0)
		return;

	/* Takes the pragmas of the end of the input one by one, in source order. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		for (pragma = token->pragmas; pragma != NULL; pragma = pragma->next) {
			if (pragma->claimed == 0)
				break;
		}

		if (pragma == NULL)
			break;

		/* A directive is read as an external declaration; a loop pragma has no place here. */
		if (pragma->kind == FE_PRAGMA_OMP) {
			fe_omp_parse_pragma(ctx, FE_OMP_AT_FILE);
		} else {
			fe_pragma_claim(&ctx->lexer, pragma);
			zc_warning(ctx->diag, &pragma->loc, "pragma ignored here");
		}
	}
}

/*
 * Appends the S-expression of a construct.
 *
 * The form is (omp KIND PLACE [NAME] CLAUSE... BODY): NAME only for critical,
 * BODY the associated statement or - for none.
 */
void
fe_omp_dump(
	const struct fe_omp *omp,
	struct zc_buf *out)
{
	const char *kind_name;
	unsigned index;

	/* The kind is written as the directive is spelled; the deprecated master spellings keep theirs. */
	kind_name = "?";
	if ((unsigned)omp->kind < ZC_COUNTOF(kind_names))
		kind_name = kind_names[omp->kind];

	if (omp->kind == FE_OMP_MASKED && omp->master_spelling != 0)
		kind_name = "master";

	if (omp->kind == FE_OMP_PARALLEL_MASKED && omp->master_spelling != 0)
		kind_name = "parallel-master";

	zc_buf_puts(out, "(omp ");
	zc_buf_puts(out, kind_name);

	/* The place the directive stood at. */
	zc_buf_putc(out, ' ');
	if ((unsigned)omp->place < ZC_COUNTOF(place_names))
		zc_buf_puts(out, place_names[omp->place]);
	else
		zc_buf_puts(out, "?");

	/* A critical construct shows its name, or a dash for the unnamed one. */
	if (omp->kind == FE_OMP_CRITICAL) {
		zc_buf_putc(out, ' ');
		if (omp->critical_name != NULL)
			zc_buf_puts(out, omp->critical_name);
		else
			zc_buf_putc(out, '-');
	}

	/* The clauses in source order. */
	for (index = 0; index < omp->clause_count; index++) {
		zc_buf_putc(out, ' ');
		dump_clause(&omp->clauses[index], out);
	}

	/* The associated statement. */
	zc_buf_putc(out, ' ');
	if (omp->body == NULL)
		zc_buf_putc(out, '-');
	else
		fe_stmt_dump(omp->body, out);

	zc_buf_putc(out, ')');
}

/*
 * Adds a symbol to a set unless it is there.
 *
 * The set grows by copying into an arena array twice as large (4 the first
 * time); the old array stays in the arena.
 */
void
fe_omp_symbols_add(
	struct fe_ctx *ctx,
	struct fe_omp_symbols *set,
	struct fe_symbol *symbol)
{
	struct fe_symbol **grown;
	unsigned capacity;
	unsigned index;
	int is_member;

	/* A symbol is in a set once. */
	is_member = fe_omp_symbols_has(set, symbol);
	if (is_member != 0)
		return;

	/* A full set moves to a larger array. */
	if (set->count == set->capacity) {
		if (set->capacity == 0) {
			capacity = 4;
		} else {
			if (set->capacity > 0x7fffffffU)
				zc_internal_error(__FILE__, __LINE__, "a symbol set is too large");

			capacity = set->capacity * 2;
		}

		grown = zc_arena_alloc(&ctx->arena, (size_t)capacity * sizeof(*grown), 8);
		for (index = 0; index < set->count; index++)
			grown[index] = set->symbols[index];

		set->symbols = grown;
		set->capacity = capacity;
	}

	/* The new symbol goes last, so the set keeps the order of insertion. */
	set->symbols[set->count] = symbol;
	set->count++;
}

/*
 * Tells whether a set holds a symbol.
 */
int
fe_omp_symbols_has(
	const struct fe_omp_symbols *set,
	const struct fe_symbol *symbol)
{
	unsigned index;

	/* Compares the symbols by address, from the first. */
	for (index = 0; index < set->count; index++) {
		if (set->symbols[index] == symbol)
			return 1;
	}

	/* The symbol is not in the set. */
	return 0;
}

/*
 * Runs the checking passes over a construct after its statement.
 *
 * Each pass needs the result of the one before it, so the first one that
 * reports an error ends the run for this construct.
 */
void
fe_omp_finish(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	int status;

	/* The canonical loop of a loop construct. */
	status = fe_omp_loop_check(ctx, omp);
	if (status != 0)
		return;

	/* The split of a combined construct into its leaves. */
	status = fe_omp_split(ctx, omp);
	if (status != 0)
		return;

	/* The data-sharing decisions and the clause restrictions. */
	status = fe_omp_sema(ctx, omp);
	if (status != 0)
		return;

	/* The outside variables the construct refers to. */
	status = fe_omp_refs(ctx, omp);
	if (status != 0)
		return;

	/* The placement, nesting and atomic form checks; they are the last pass. */
	fe_omp_check(ctx, omp);
}

/*
 * Tells whether a token can be the name of a directive or a clause: an
 * identifier, or a keyword of C (for, default, if, static and auto are
 * directive, clause or argument names too).
 */
static int
token_is_name(
	const struct fe_token *token)
{
	/* An identifier is a name. */
	if (token->kind == FE_T_IDENT)
		return 1;

	/* A keyword is a name by its spelling. */
	if (token->kind == FE_T_KEYWORD)
		return 1;

	/* Anything else is not. */
	return 0;
}

/*
 * Returns the spelling of a token for a diagnostic: "" when it has none.
 */
static const char *
token_text(
	const struct fe_token *token)
{
	/* The end of the line has no text of its own. */
	if (token->spelling == NULL)
		return "";

	/* Succeeded: the spelling. */
	return token->spelling;
}

/*
 * Tells whether the token at distance is the punctuator: 1 or 0.
 */
static int
token_is_punct_at(
	struct fe_ctx *ctx,
	unsigned distance,
	enum fe_punct punct)
{
	const struct fe_token *token;

	/* Looks at the token. */
	token = fe_peek(&ctx->lexer, distance);
	if (token->kind != FE_T_PUNCT)
		return 0;

	/* Only the wanted punctuator matches. */
	if (token->punct != punct)
		return 0;

	/* The punctuator is there. */
	return 1;
}

/*
 * Returns the first OpenMP pragma of token that no entry has processed, or
 * NULL when there is none.
 */
static struct fe_pragma *
first_unclaimed_omp(
	const struct fe_token *token)
{
	struct fe_pragma *pragma;

	/* The pragmas of a token are in source order. */
	for (pragma = token->pragmas; pragma != NULL; pragma = pragma->next) {
		if (pragma->kind != FE_PRAGMA_OMP)
			continue;

		if (pragma->claimed != 0)
			continue;

		/* Succeeded: the first one still to be read. */
		return pragma;
	}

	/* No directive is waiting. */
	return NULL;
}

/*
 * Tells whether a pragma line is the section directive: 1 or 0.
 */
static int
pragma_is_section(
	const struct fe_pragma *pragma)
{
	int is_equal;

	/* The directive name is the first token of the line. */
	if (pragma->token_count == 0)
		return 0;

	if (pragma->tokens[0].kind != PP_TOKEN_IDENTIFIER)
		return 0;

	is_equal = strcmp(pragma->tokens[0].spelling, "section");
	if (is_equal != 0)
		return 0;

	/* Succeeded: the line is a section directive. */
	return 1;
}

/*
 * Returns the index of word in the NULL ended list, or -1 when it is not there.
 */
static int
word_index(
	const char *const *words,
	const char *word)
{
	int index;
	int is_equal;

	/* Compares the word with each entry of the list. */
	for (index = 0; words[index] != NULL; index++) {
		is_equal = strcmp(words[index], word);
		if (is_equal == 0)
			return index;
	}

	/* The word is not listed. */
	return -1;
}

/*
 * Finds the directive of the supported set written with the words first and
 * second (NULL for a one-word name): the table row, or NULL.
 */
static const struct omp_directive *
find_directive(
	const char *first,
	const char *second)
{
	unsigned index;
	int is_equal;

	/* Looks for the row of both words. */
	for (index = 0; index < ZC_COUNTOF(directives); index++) {
		is_equal = strcmp(directives[index].first, first);
		if (is_equal != 0)
			continue;

		/* A one-word name has no second word in its row either. */
		if (second == NULL) {
			if (directives[index].second == NULL)
				return &directives[index];

			continue;
		}

		if (directives[index].second == NULL)
			continue;

		is_equal = strcmp(directives[index].second, second);
		if (is_equal == 0)
			return &directives[index];
	}

	/* The name is not in the supported set. */
	return NULL;
}

/*
 * Reads the name of the directive from the line and tells where it may
 * stand: the table row, or NULL after the diagnostic (the line is then not
 * read any further).
 *
 * Procedure referenced: [OMP52] 3.1 (the directive name), 17.3 (the
 * combined names: parallel with for, sections, masked or master); the names
 * of 5.2 that are not in the supported set are named in the unsupported
 * list.
 */
static const struct omp_directive *
read_directive_name(
	struct fe_ctx *ctx,
	enum fe_omp_place place)
{
	const struct fe_token *token;
	const struct omp_directive *directive;
	struct zc_loc loc;
	const char *first;
	const char *second;
	const char *last;
	int is_name;
	int is_equal;

	/* A directive name is a word; a line with none says so. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	is_name = token_is_name(token);
	if (is_name == 0) {
		zc_error(ctx->diag, &loc, "expected an OpenMP directive name");
		return NULL;
	}

	first = token->spelling;
	fe_advance(&ctx->lexer);

	/* A name of 5.2 the front end does not read yet is refused by its first word. */
	if (word_index(unsupported_directives, first) >= 0) {
		zc_error(ctx->diag, &loc, "OpenMP directive '%s' is not supported", first);
		return NULL;
	}

	/* A section directive means something only inside sections, which reads it itself. */
	is_equal = strcmp(first, "section");
	if (is_equal == 0) {
		zc_error(ctx->diag, &loc, "the section directive must appear inside a sections construct");
		return NULL;
	}

	/* parallel may be followed by the name of the construct it is combined with. */
	second = NULL;
	is_equal = strcmp(first, "parallel");
	token = fe_peek(&ctx->lexer, 0);
	is_name = token_is_name(token);
	if (is_equal == 0 && is_name != 0) {
		is_equal = strcmp(token->spelling, "loop");
		if (is_equal == 0) {
			zc_error(ctx->diag, &loc, "OpenMP directive '%s' is not supported", first);
			return NULL;
		}

		if (word_index(combined_words, token->spelling) >= 0) {
			second = token->spelling;
			fe_advance(&ctx->lexer);
		}
	}

	/* A loop or masked construct combined with simd or taskloop is not in the supported set. */
	last = first;
	if (second != NULL)
		last = second;

	token = fe_peek(&ctx->lexer, 0);
	is_name = token_is_name(token);
	if (is_name != 0) {
		is_equal = strcmp(last, "for");
		if (is_equal == 0) {
			is_equal = strcmp(token->spelling, "simd");
			if (is_equal == 0) {
				zc_error(ctx->diag, &loc, "OpenMP directive '%s' is not supported", first);
				return NULL;
			}
		}

		if (word_index(masked_words, last) >= 0) {
			is_equal = strcmp(token->spelling, "taskloop");
			if (is_equal == 0) {
				zc_error(ctx->diag, &loc, "OpenMP directive '%s' is not supported", first);
				return NULL;
			}
		}
	}

	/* The words name a directive of the supported set, or none. */
	directive = find_directive(first, second);
	if (directive == NULL) {
		zc_error(ctx->diag, &loc, "unknown OpenMP directive '%s'", first);
		return NULL;
	}

	/* requires belongs at file scope; every other directive of the set belongs inside a function. */
	if (directive->kind == FE_OMP_REQUIRES) {
		if (place != FE_OMP_AT_FILE) {
			zc_error(ctx->diag, &loc, "the requires directive must appear at file scope");
			return NULL;
		}
	} else if (place == FE_OMP_AT_FILE) {
		zc_error(ctx->diag, &loc, "OpenMP directive '%s' cannot appear at file scope", directive->written);
		return NULL;
	}

	/* Succeeded: the directive is known and may stand here. */
	return directive;
}

/*
 * Reads the rest of the line after the directive name: the name of a
 * critical construct, the clauses, the list of flush, and the clauses a
 * directive implies.  Everything is read inside the pushed tokens of the
 * line; the first error ends the reading.
 */
static void
read_directive_line(
	struct omp_reader *reader)
{
	struct fe_ctx *ctx;
	const struct fe_token *token;
	int status;

	ctx = reader->ctx;
	status = 0;

	/* critical may name the region before its clauses. */
	if (reader->omp->kind == FE_OMP_CRITICAL)
		status = read_critical_name(reader);

	/* The clauses in the order they are written. */
	if (status == 0)
		status = read_clauses(reader);

	/* flush takes its list after the clauses. */
	if (status == 0 && reader->omp->kind == FE_OMP_FLUSH)
		status = read_flush_list(reader);

	/* A hint other than none needs a name to be told apart (15.2). */
	if (status == 0 && reader->has_hint != 0 && reader->hint_value != 0 && reader->omp->critical_name == NULL) {
		zc_error(ctx->diag, &reader->hint_loc, "a critical construct with a hint must have a name");
		status = -1;
	}

	/* Nothing may follow the clauses. */
	if (status == 0) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_EOF) {
			zc_error(ctx->diag, &token->loc, "extra tokens after the OpenMP directive");
			status = -1;
		}
	}

	/* A directive without errors gets the clauses the specification implies. */
	if (status == 0)
		add_implicit_clauses(reader);
}

/*
 * Reads the "(name)" of a critical directive, when there is one: 0, or -1
 * after a diagnostic.
 *
 * Procedure referenced: [OMP52] 15.2 (critical [(name) [[,] hint(expr)]]).
 */
static int
read_critical_name(
	struct omp_reader *reader)
{
	struct fe_ctx *ctx;
	const struct fe_token *token;
	int is_open;
	int status;

	ctx = reader->ctx;

	/* The name is optional. */
	is_open = token_is_punct_at(ctx, 0, FE_P_LPAREN);
	if (is_open == 0)
		return 0;

	fe_advance(&ctx->lexer);

	/* The name is one identifier. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_IDENT) {
		zc_error(ctx->diag, &token->loc, "expected an identifier in the critical directive");
		return -1;
	}

	reader->omp->critical_name = token->spelling;
	fe_advance(&ctx->lexer);

	/* The parenthesis closes the name. */
	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the critical name");
	if (status == 0)
		return -1;

	/* Succeeded: the name is read. */
	return 0;
}

/*
 * Reads the clauses up to the end of the line, or up to a token that is no
 * clause name: 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [OMP52] 3.1 (clauses may be separated by commas).
 */
static int
read_clauses(
	struct omp_reader *reader)
{
	struct fe_ctx *ctx;
	const struct fe_token *token;
	int is_comma;
	int is_name;
	int status;

	ctx = reader->ctx;

	/* Reads one clause after another. */
	for (;;) {
		/* A comma may stand before a clause. */
		is_comma = token_is_punct_at(ctx, 0, FE_P_COMMA);
		if (is_comma != 0)
			fe_advance(&ctx->lexer);

		/* Anything that is not a clause name ends the clauses; the caller tells what is left. */
		token = fe_peek(&ctx->lexer, 0);
		is_name = token_is_name(token);
		if (is_name == 0)
			break;

		status = read_clause(reader);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the clauses are read. */
	return 0;
}

/*
 * Tells whether the directive accepts the clause name: 1 or 0.
 */
static int
clause_is_accepted(
	const struct omp_reader *reader,
	const char *name)
{
	/* The first list is the directive's own. */
	if (word_index(reader->directive->clauses_a, name) >= 0)
		return 1;

	/* A combined name adds the clauses of its second construct. */
	if (reader->directive->clauses_b != NULL) {
		if (word_index(reader->directive->clauses_b, name) >= 0)
			return 1;
	}

	/* The directive does not take it. */
	return 0;
}

/*
 * Returns the kind of the clause name: OMP_CL_UNSUPPORTED for one that is
 * known but not read yet.  The name has been found in the directive's list,
 * so it is in the table.
 */
static enum omp_clause_id
clause_id_of(
	const char *name)
{
	unsigned index;
	int is_equal;

	/* Looks the name up in the table. */
	for (index = 0; index < ZC_COUNTOF(clause_names); index++) {
		is_equal = strcmp(clause_names[index].name, name);
		if (is_equal == 0)
			return clause_names[index].id;
	}

	/* A name no table knows is not read either. */
	return OMP_CL_UNSUPPORTED;
}

/*
 * Reads one clause, with its argument: 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [OMP52] 3.1 (a clause is its name and an optional
 * parenthesized argument list).
 */
static int
read_clause(
	struct omp_reader *reader)
{
	struct fe_ctx *ctx;
	const struct fe_token *token;
	struct zc_loc loc;
	const char *name;
	unsigned long bit;
	enum omp_clause_id id;
	int accepted;
	int once;
	int status;

	ctx = reader->ctx;
	token = fe_peek(&ctx->lexer, 0);
	name = token->spelling;
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* The directive must take the clause. */
	accepted = clause_is_accepted(reader, name);
	if (accepted == 0) {
		zc_error(ctx->diag, &loc, "clause '%s' cannot appear on directive '%s'", name, reader->directive->written);
		return -1;
	}

	/* A clause of the specification the front end does not read yet is refused. */
	id = clause_id_of(name);
	if (id == OMP_CL_UNSUPPORTED) {
		zc_error(ctx->diag, &loc, "OpenMP clause '%s' is not supported", name);
		return -1;
	}

	/* These clauses are given once on a directive; the memory-order and atomic clauses count their own way. */
	once = 0;
	switch (id) {
	case OMP_CL_IF:
	case OMP_CL_NUM_THREADS:
	case OMP_CL_DEFAULT:
	case OMP_CL_PROC_BIND:
	case OMP_CL_SCHEDULE:
	case OMP_CL_ORDER:
	case OMP_CL_NOWAIT:
	case OMP_CL_FILTER:
	case OMP_CL_HINT:
	case OMP_CL_ATOMIC_DEFAULT_MEM_ORDER:
		once = 1;
		break;
	default:
		break;
	}

	bit = 1UL << (unsigned)id;
	if (once != 0) {
		if ((reader->seen & bit) != 0) {
			zc_error(ctx->diag, &loc, "clause '%s' appears more than once", name);
			return -1;
		}

		reader->seen |= bit;
	}

	/* Each clause reads its own argument. */
	status = 0;
	switch (id) {
	case OMP_CL_IF:
		status = read_if_clause(reader, &loc);
		break;
	case OMP_CL_NUM_THREADS:
		status = read_integer_clause(reader, FE_OMP_C_NUM_THREADS, name, &loc);
		break;
	case OMP_CL_FILTER:
		status = read_integer_clause(reader, FE_OMP_C_FILTER, name, &loc);
		break;
	case OMP_CL_DEFAULT:
		status = read_word_clause(reader, FE_OMP_C_DEFAULT, name, default_words, FE_OMP_DEF_SHARED, &loc);
		break;
	case OMP_CL_PROC_BIND:
		status = read_word_clause(reader, FE_OMP_C_PROC_BIND, name, proc_bind_words, FE_OMP_PB_PRIMARY, &loc);
		break;
	case OMP_CL_PRIVATE:
		status = read_variable_clause(reader, FE_OMP_C_PRIVATE, name, &loc);
		break;
	case OMP_CL_FIRSTPRIVATE:
		status = read_variable_clause(reader, FE_OMP_C_FIRSTPRIVATE, name, &loc);
		break;
	case OMP_CL_LASTPRIVATE:
		status = read_variable_clause(reader, FE_OMP_C_LASTPRIVATE, name, &loc);
		break;
	case OMP_CL_SHARED:
		status = read_variable_clause(reader, FE_OMP_C_SHARED, name, &loc);
		break;
	case OMP_CL_REDUCTION:
		status = read_variable_clause(reader, FE_OMP_C_REDUCTION, name, &loc);
		break;
	case OMP_CL_SCHEDULE:
		status = read_schedule_clause(reader, &loc);
		break;
	case OMP_CL_ORDER:
		status = read_order_clause(reader, &loc);
		break;
	case OMP_CL_NOWAIT:
		status = read_nowait_clause(reader, &loc);
		break;
	case OMP_CL_HINT:
		status = read_hint_clause(reader, &loc);
		break;
	case OMP_CL_SEQ_CST:
	case OMP_CL_ACQ_REL:
	case OMP_CL_RELEASE:
	case OMP_CL_ACQUIRE:
	case OMP_CL_RELAXED:
		status = read_memory_order_clause(reader, id, name, &loc);
		break;
	case OMP_CL_READ:
	case OMP_CL_WRITE:
	case OMP_CL_UPDATE:
	case OMP_CL_CAPTURE:
		status = read_atomic_clause(reader, id, name, &loc);
		break;
	case OMP_CL_ATOMIC_DEFAULT_MEM_ORDER:
		status = read_requires_clause(reader, &loc);
		break;
	default:
		status = -1;
		break;
	}

	/* Reports whether the clause was read. */
	if (status != 0)
		return -1;

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Consumes the "(" of a clause argument: 0, or -1 after a diagnostic.
 */
static int
expect_open(
	struct fe_ctx *ctx)
{
	int status;

	/* The argument list starts with a parenthesis. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "the clause name");
	if (status == 0)
		return -1;

	/* Succeeded: the parenthesis is consumed. */
	return 0;
}

/*
 * Consumes the ")" that ends a clause argument: 0, or -1 after a diagnostic.
 */
static int
expect_close(
	struct fe_ctx *ctx)
{
	int status;

	/* The argument list ends with a parenthesis. */
	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the clause arguments");
	if (status == 0)
		return -1;

	/* Succeeded: the parenthesis is consumed. */
	return 0;
}

/*
 * Appends a clause to the clauses of the line.
 */
static void
push_clause(
	struct omp_reader *reader,
	const struct fe_omp_clause *clause)
{
	/* The vector keeps a copy, in source order. */
	*(struct fe_omp_clause *)zc_vec_push(&reader->clauses) = *clause;
}

/*
 * Reads the expression of a clause: one assignment expression (a comma ends
 * it, so a list of two is the error of the closing parenthesis), typed
 * unless the front end only checks the syntax.
 *
 * Procedure referenced: [OMP52] 3.1 (clause arguments are C expressions in
 * the scope outside the construct).
 */
static struct fe_expr *
read_expression(
	struct omp_reader *reader)
{
	struct fe_ctx *ctx;
	struct fe_expr *expr;
	struct fe_expr *typed;

	ctx = reader->ctx;

	/* Reads the expression with the tokens of the line. */
	expr = fe_parse_assignment(ctx);

	/* The syntax-only mode has no typing. */
	if (ctx->options->syntax_only != 0)
		return expr;

	/* Types the whole tree and inserts the conversions. */
	typed = fe_sema_full_expr(ctx, expr);

	/* Succeeded: the typed expression. */
	return typed;
}

/*
 * Checks that the argument of a clause has an integer type and, for
 * num_threads and the chunk of schedule, that it is positive when it is a
 * constant: 0, or -1 after a diagnostic.  The syntax-only mode checks
 * nothing.
 *
 * Procedure referenced: [OMP52] 10.1.2 (num_threads: a positive integer
 * expression), 11.5.3 (schedule: chunk_size is a positive integer
 * expression), 10.5.1 (filter: an integer expression).
 */
static int
check_integer_argument(
	struct omp_reader *reader,
	struct fe_expr *expr,
	const char *name,
	int must_be_positive)
{
	struct fe_ctx *ctx;
	struct fe_const value;
	uint64_t bits;
	uint64_t width;
	int is_integer;
	int is_negative;
	int status;

	ctx = reader->ctx;

	/* The syntax-only mode has no types. */
	if (ctx->options->syntax_only != 0)
		return 0;

	/* An expression that failed to type was diagnosed already. */
	if (expr == NULL || expr->type == NULL)
		return 0;

	/* The argument is an integer. */
	is_integer = fe_type_is_integer(expr->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &expr->loc, "the argument of '%s' must have integer type", name);
		return -1;
	}

	if (must_be_positive == 0)
		return 0;

	/* A constant must be above zero; another value is known only when the program runs. */
	status = fe_const_eval(ctx, expr, FE_CONST_INTEGRAL, &value);
	if (status < 0)
		return -1;

	if (status == 0)
		return 0;

	if (value.kind != FE_CONST_INT)
		return 0;

	/* Reads the value in its type: the bits are wrapped to the width, a signed type's top bit is its sign. */
	bits = value.bits;
	width = fe_type_size(ctx, value.type, &expr->loc) * 8;
	is_negative = 0;
	if (width > 0 && width < 64) {
		bits &= (((uint64_t)1) << width) - 1;
		if ((bits >> (width - 1)) != 0)
			is_negative = 1;
	} else if (width == 64) {
		if ((bits >> 63) != 0)
			is_negative = 1;
	} else if (width == 128) {
		if ((value.bits_high >> 63) != 0)
			is_negative = 1;

		/* A value that 64 bits do not hold is not zero. */
		if (value.bits_high != 0)
			bits = 1;
	}

	status = fe_type_is_signed(ctx, value.type);
	if (status == 0)
		is_negative = 0;

	if (is_negative != 0 || bits == 0) {
		zc_error(ctx->diag, &expr->loc, "the argument of '%s' must be positive", name);
		return -1;
	}

	/* Succeeded: the argument is a positive integer or not a constant. */
	return 0;
}

/*
 * Reads "if ([parallel :] expr)": 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [OMP52] 3.4 (the if clause and its directive-name
 * modifier; parallel is the modifier of the constructs that contain a
 * parallel construct).
 */
static int
read_if_clause(
	struct omp_reader *reader,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	struct fe_expr *expr;
	const struct fe_token *token;
	unsigned long errors_before;
	int is_name;
	int is_colon;
	int is_parallel;
	int status;

	ctx = reader->ctx;
	memset(&clause, 0, sizeof(clause));
	clause.kind = FE_OMP_C_IF;
	clause.loc = *loc;

	/* The argument is in parentheses. */
	status = expect_open(ctx);
	if (status != 0)
		return -1;

	/* A name and a colon at the start is the directive-name modifier. */
	token = fe_peek(&ctx->lexer, 0);
	is_name = token_is_name(token);
	is_colon = token_is_punct_at(ctx, 1, FE_P_COLON);
	if (is_name != 0 && is_colon != 0) {
		is_parallel = strcmp(token->spelling, "parallel");
		if (is_parallel != 0 || reader->directive->includes_parallel == 0) {
			zc_error(ctx->diag, &token->loc, "if clause modifier '%s' is not allowed here", token->spelling);
			return -1;
		}

		clause.modifiers = 1;
		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);
	}

	/* The condition is a scalar expression, as in an if statement. */
	errors_before = ctx->diag->error_count;
	expr = read_expression(reader);
	if (ctx->diag->error_count != errors_before)
		return -1;

	if (ctx->options->syntax_only == 0)
		expr = fe_sema_condition(ctx, expr);

	if (ctx->diag->error_count != errors_before)
		return -1;

	clause.expr = expr;

	/* The parenthesis closes the argument. */
	status = expect_close(ctx);
	if (status != 0)
		return -1;

	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads "name (expr)" of num_threads and filter: 0, or -1 after a
 * diagnostic.
 *
 * Procedure referenced: [OMP52] 10.1.2 (num_threads), 10.5.1 (filter).
 */
static int
read_integer_clause(
	struct omp_reader *reader,
	enum fe_omp_clause_kind kind,
	const char *name,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	struct fe_expr *expr;
	unsigned long errors_before;
	int status;

	ctx = reader->ctx;
	memset(&clause, 0, sizeof(clause));
	clause.kind = kind;
	clause.loc = *loc;

	/* The argument is in parentheses. */
	status = expect_open(ctx);
	if (status != 0)
		return -1;

	/* Reads the expression and checks its type; num_threads must also be positive. */
	errors_before = ctx->diag->error_count;
	expr = read_expression(reader);
	if (ctx->diag->error_count != errors_before)
		return -1;

	status = check_integer_argument(reader, expr, name, kind == FE_OMP_C_NUM_THREADS);
	if (status != 0)
		return -1;

	clause.expr = expr;

	/* The parenthesis closes the argument. */
	status = expect_close(ctx);
	if (status != 0)
		return -1;

	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reports an argument of a clause that is not one of the clause's words.
 */
static void
unknown_argument(
	struct fe_ctx *ctx,
	const struct fe_token *token,
	const char *clause)
{
	/* Names the word that was written, at its place. */
	zc_error(ctx->diag, &token->loc, "unknown argument '%s' for clause '%s'", token_text(token), clause);
}

/*
 * Reads "name (word)" of default and proc_bind: the value is first_value
 * plus the index of the word.  0, or -1 after a diagnostic.
 *
 * Procedure referenced: [OMP52] 5.4.1 (default), 10.1.4 (proc_bind).
 */
static int
read_word_clause(
	struct omp_reader *reader,
	enum fe_omp_clause_kind kind,
	const char *name,
	const char *const *words,
	int first_value,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	const struct fe_token *token;
	int index;
	int is_name;
	int status;

	ctx = reader->ctx;
	memset(&clause, 0, sizeof(clause));
	clause.kind = kind;
	clause.loc = *loc;

	/* The argument is in parentheses. */
	status = expect_open(ctx);
	if (status != 0)
		return -1;

	/* The argument is one of the clause's words. */
	token = fe_peek(&ctx->lexer, 0);
	index = -1;
	is_name = token_is_name(token);
	if (is_name != 0)
		index = word_index(words, token->spelling);

	if (index < 0) {
		unknown_argument(ctx, token, name);
		return -1;
	}

	fe_advance(&ctx->lexer);
	clause.value = first_value + index;

	/* The parenthesis closes the argument. */
	status = expect_close(ctx);
	if (status != 0)
		return -1;

	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads the clauses with a list of variables: private, firstprivate,
 * lastprivate, shared and reduction.  0, or -1 after a diagnostic.
 *
 * Procedure referenced: [OMP52] 5.4.3 (private), 5.4.4 (firstprivate),
 * 5.4.5 (lastprivate and its conditional modifier), 5.4.2 (shared), 5.5.8
 * (reduction and its modifiers).
 */
static int
read_variable_clause(
	struct omp_reader *reader,
	enum fe_omp_clause_kind kind,
	const char *name,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	const struct fe_token *token;
	int is_name;
	int is_colon;
	int is_conditional;
	int status;

	ctx = reader->ctx;
	memset(&clause, 0, sizeof(clause));
	clause.kind = kind;
	clause.loc = *loc;

	/* The list is in parentheses. */
	status = expect_open(ctx);
	if (status != 0)
		return -1;

	/* lastprivate may start with a modifier, which is not supported. */
	if (kind == FE_OMP_C_LASTPRIVATE) {
		token = fe_peek(&ctx->lexer, 0);
		is_name = token_is_name(token);
		is_colon = token_is_punct_at(ctx, 1, FE_P_COLON);
		if (is_name != 0 && is_colon != 0) {
			is_conditional = strcmp(token->spelling, "conditional");
			if (is_conditional == 0)
				zc_error(ctx->diag, &token->loc, "OpenMP clause '%s' with the 'conditional' modifier is not supported", name);
			else
				unknown_argument(ctx, token, name);

			return -1;
		}
	}

	/* reduction starts with its modifier and identifier. */
	if (kind == FE_OMP_C_REDUCTION) {
		status = read_reduction_operator(reader, &clause);
		if (status != 0)
			return -1;
	}

	/* The variables, up to and including the closing parenthesis. */
	status = read_variable_list(reader, &clause, kind == FE_OMP_C_REDUCTION);
	if (status != 0)
		return -1;

	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads the "[modifier ,] identifier :" of reduction: 0, or -1 after a
 * diagnostic.  The identifier goes to clause->value.
 *
 * Procedure referenced: [OMP52] 5.5.8 (reduction([reduction-modifier,]
 * reduction-identifier : list)), 5.5.3 Table 5.1 (the identifiers of C).
 */
static int
read_reduction_operator(
	struct omp_reader *reader,
	struct fe_omp_clause *clause)
{
	struct fe_ctx *ctx;
	const struct fe_token *token;
	const char *modifier;
	int operator_id;
	int is_comma;
	int is_name;
	int is_equal;
	int status;

	ctx = reader->ctx;

	/* A word and a comma at the start is the modifier: default is the one that has no effect here. */
	token = fe_peek(&ctx->lexer, 0);
	is_name = token_is_name(token);
	is_comma = token_is_punct_at(ctx, 1, FE_P_COMMA);
	if (is_name != 0 && is_comma != 0) {
		modifier = token->spelling;
		is_equal = strcmp(modifier, "default");
		if (is_equal != 0) {
			if (word_index(reduction_modifier_words, modifier) >= 0)
				zc_error(ctx->diag, &token->loc, "OpenMP clause 'reduction' with the '%s' modifier is not supported", modifier);
			else
				unknown_argument(ctx, token, "reduction");

			return -1;
		}

		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);
	}

	/* The reduction identifier: an operator of C, or max or min. */
	token = fe_peek(&ctx->lexer, 0);
	operator_id = -1;
	if (token->kind == FE_T_PUNCT) {
		switch (token->punct) {
		case FE_P_PLUS:
			operator_id = FE_OMP_RED_ADD;
			break;
		case FE_P_MINUS:
			operator_id = FE_OMP_RED_SUB;
			break;
		case FE_P_STAR:
			operator_id = FE_OMP_RED_MUL;
			break;
		case FE_P_AMP:
			operator_id = FE_OMP_RED_AND;
			break;
		case FE_P_PIPE:
			operator_id = FE_OMP_RED_OR;
			break;
		case FE_P_CARET:
			operator_id = FE_OMP_RED_XOR;
			break;
		case FE_P_ANDAND:
			operator_id = FE_OMP_RED_LAND;
			break;
		case FE_P_OROR:
			operator_id = FE_OMP_RED_LOR;
			break;
		default:
			break;
		}
	} else if (token->kind == FE_T_IDENT) {
		is_equal = strcmp(token->spelling, "max");
		if (is_equal == 0)
			operator_id = FE_OMP_RED_MAX;

		is_equal = strcmp(token->spelling, "min");
		if (is_equal == 0)
			operator_id = FE_OMP_RED_MIN;
	}

	if (operator_id < 0) {
		zc_error(ctx->diag, &token->loc, "unknown reduction identifier '%s'", token_text(token));
		return -1;
	}

	fe_advance(&ctx->lexer);
	clause->value = operator_id;

	/* A colon separates the identifier from the list. */
	status = fe_expect_punct(&ctx->lexer, FE_P_COLON, "the reduction identifier");
	if (status == 0)
		return -1;

	/* Succeeded: the identifier is read. */
	return 0;
}

/*
 * Reads the names of a list of variables after the opening parenthesis, up
 * to and including the closing one, into clause: 0, or -1 after a
 * diagnostic.  allow_section is 1 for reduction, whose name followed by a
 * "[" is an array section.
 *
 * Procedure referenced: [OMP52] 3.2.1 (a list item of a data-sharing
 * clause names a variable), 3.2.5 (array sections).
 */
static int
read_variable_list(
	struct omp_reader *reader,
	struct fe_omp_clause *clause,
	int allow_section)
{
	struct fe_ctx *ctx;
	struct fe_omp_item item;
	struct fe_omp_item *items;
	struct fe_symbol *symbol;
	struct fe_scope *decl_scope;
	const struct fe_token *token;
	struct zc_vec list;
	unsigned count;
	unsigned index;
	int is_comma;
	int is_bracket;
	int failed;

	ctx = reader->ctx;
	zc_vec_init(&list, sizeof(struct fe_omp_item));
	failed = 0;

	/* Reads one name after another, separated by commas. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);

		/* A list item is the name of a variable declared before the construct. */
		if (token->kind != FE_T_IDENT) {
			zc_error(ctx->diag, &token->loc, "'%s' is not a variable", token_text(token));
			failed = 1;
			break;
		}

		symbol = fe_scope_lookup_scope(ctx, token->spelling, &decl_scope);
		if (symbol == NULL) {
			zc_error(ctx->diag, &token->loc, "undeclared identifier '%s'", token->spelling);
			failed = 1;
			break;
		}

		if (symbol->kind != FE_SYM_OBJECT) {
			zc_error(ctx->diag, &token->loc, "'%s' is not a variable", token->spelling);
			failed = 1;
			break;
		}

		/* Keeps the name with what it meant outside the construct. */
		memset(&item, 0, sizeof(item));
		item.name = token->spelling;
		item.loc = token->loc;
		item.original = symbol;
		item.original_depth = decl_scope->depth;

		/*
		 * Every list but private refers to the variable of the constructs
		 * around this one, so it is bound through them like a use of the
		 * name; the new construct is not open yet and does not count.
		 */
		if (clause->kind != FE_OMP_C_PRIVATE) {
			item.original = fe_omp_bind_implicit(ctx, symbol, &token->loc);
			if (item.original != symbol) {
				fe_scope_lookup_scope(ctx, item.original->name, &decl_scope);
				if (decl_scope != NULL)
					item.original_depth = decl_scope->depth;
			}
		}

		*(struct fe_omp_item *)zc_vec_push(&list) = item;
		fe_advance(&ctx->lexer);

		/* An array section is not supported. */
		is_bracket = token_is_punct_at(ctx, 0, FE_P_LBRACKET);
		if (allow_section != 0 && is_bracket != 0) {
			token = fe_peek(&ctx->lexer, 0);
			zc_error(ctx->diag, &token->loc, "OpenMP clause 'reduction' with an array section is not supported");
			failed = 1;
			break;
		}

		/* A comma goes on with the next name; anything else ends the list. */
		is_comma = token_is_punct_at(ctx, 0, FE_P_COMMA);
		if (is_comma == 0)
			break;

		fe_advance(&ctx->lexer);
	}

	/* The parenthesis closes the list. */
	if (failed == 0) {
		if (expect_close(ctx) != 0)
			failed = 1;
	}

	/* The items move into the arena, where the tree keeps them. */
	count = (unsigned)list.count;
	if (failed == 0 && count != 0) {
		items = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(*items), 8);
		for (index = 0; index < count; index++)
			items[index] = *(struct fe_omp_item *)zc_vec_at(&list, index);

		clause->items = items;
		clause->item_count = count;
	}

	zc_vec_free(&list);

	/* Reports whether the list was read. */
	if (failed != 0)
		return -1;

	/* Succeeded: the list is read. */
	return 0;
}

/*
 * Reads "schedule ([modifier [, modifier] :] kind [, chunk])": 0, or -1
 * after a diagnostic.
 *
 * Procedure referenced: [OMP52] 11.5.3 (the schedule clause: the modifiers
 * monotonic, nonmonotonic and simd; the kinds static, dynamic, guided, auto
 * and runtime; chunk_size is a positive integer expression and is not
 * allowed with auto and runtime).
 */
static int
read_schedule_clause(
	struct omp_reader *reader,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	struct fe_expr *chunk;
	const struct fe_token *token;
	unsigned long errors_before;
	unsigned modifiers;
	unsigned bit;
	unsigned given;
	int kind;
	int is_name;
	int is_comma;
	int is_equal;
	int status;

	ctx = reader->ctx;
	memset(&clause, 0, sizeof(clause));
	clause.kind = FE_OMP_C_SCHEDULE;
	clause.loc = *loc;

	/* The argument is in parentheses. */
	status = expect_open(ctx);
	if (status != 0)
		return -1;

	/* At most two modifiers come first, each followed by a comma or by the colon. */
	modifiers = 0;
	given = 0;
	while (given < 2) {
		token = fe_peek(&ctx->lexer, 0);
		is_name = token_is_name(token);
		if (is_name == 0)
			break;

		bit = 0;
		is_equal = strcmp(token->spelling, "monotonic");
		if (is_equal == 0)
			bit = FE_OMP_SCHED_MONOTONIC;

		is_equal = strcmp(token->spelling, "nonmonotonic");
		if (is_equal == 0)
			bit = FE_OMP_SCHED_NONMONOTONIC;

		is_equal = strcmp(token->spelling, "simd");
		if (is_equal == 0) {
			zc_error(ctx->diag, &token->loc, "OpenMP clause 'schedule' with the 'simd' modifier is not supported");
			return -1;
		}

		if (bit == 0)
			break;

		modifiers |= bit;
		given++;
		fe_advance(&ctx->lexer);

		is_comma = token_is_punct_at(ctx, 0, FE_P_COMMA);
		if (is_comma == 0)
			break;

		fe_advance(&ctx->lexer);
	}

	/* The two ordering modifiers contradict each other. */
	if ((modifiers & FE_OMP_SCHED_MONOTONIC) != 0 && (modifiers & FE_OMP_SCHED_NONMONOTONIC) != 0) {
		zc_error(ctx->diag, &clause.loc, "monotonic and nonmonotonic cannot both be given");
		return -1;
	}

	/* The modifiers are separated from the kind by a colon. */
	if (given != 0) {
		status = fe_expect_punct(&ctx->lexer, FE_P_COLON, "the schedule modifiers");
		if (status == 0)
			return -1;
	}

	/* The kind is one of the five words. */
	token = fe_peek(&ctx->lexer, 0);
	kind = -1;
	is_name = token_is_name(token);
	if (is_name != 0)
		kind = word_index(sched_names, token->spelling);

	if (kind < 0) {
		unknown_argument(ctx, token, "schedule");
		return -1;
	}

	fe_advance(&ctx->lexer);
	clause.value = kind;
	clause.modifiers = modifiers;

	/* A chunk size may follow, except for auto and runtime. */
	is_comma = token_is_punct_at(ctx, 0, FE_P_COMMA);
	if (is_comma != 0) {
		fe_advance(&ctx->lexer);

		errors_before = ctx->diag->error_count;
		chunk = read_expression(reader);
		if (ctx->diag->error_count != errors_before)
			return -1;

		if (kind == FE_OMP_SCHED_AUTO || kind == FE_OMP_SCHED_RUNTIME) {
			zc_error(ctx->diag, &chunk->loc, "a chunk size cannot be given with schedule(%s)", sched_names[kind]);
			return -1;
		}

		status = check_integer_argument(reader, chunk, "schedule", 1);
		if (status != 0)
			return -1;

		clause.expr = chunk;
	}

	/* The parenthesis closes the argument. */
	status = expect_close(ctx);
	if (status != 0)
		return -1;

	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads "order ([reproducible: | unconstrained:] concurrent)": 0, or -1
 * after a diagnostic.
 *
 * Procedure referenced: [OMP52] 10.3 (the order clause).
 */
static int
read_order_clause(
	struct omp_reader *reader,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	const struct fe_token *token;
	int index;
	int is_name;
	int is_colon;
	int status;

	ctx = reader->ctx;
	memset(&clause, 0, sizeof(clause));
	clause.kind = FE_OMP_C_ORDER;
	clause.loc = *loc;

	/* The argument is in parentheses. */
	status = expect_open(ctx);
	if (status != 0)
		return -1;

	/* A modifier and a colon may come first. */
	token = fe_peek(&ctx->lexer, 0);
	is_name = token_is_name(token);
	is_colon = token_is_punct_at(ctx, 1, FE_P_COLON);
	if (is_name != 0 && is_colon != 0) {
		index = word_index(order_modifier_words, token->spelling);
		if (index < 0) {
			unknown_argument(ctx, token, "order");
			return -1;
		}

		clause.modifiers = (unsigned)index + 1;
		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);
	}

	/* The argument is concurrent. */
	token = fe_peek(&ctx->lexer, 0);
	index = -1;
	is_name = token_is_name(token);
	if (is_name != 0)
		index = word_index(order_words, token->spelling);

	if (index < 0) {
		unknown_argument(ctx, token, "order");
		return -1;
	}

	fe_advance(&ctx->lexer);

	/* The parenthesis closes the argument. */
	status = expect_close(ctx);
	if (status != 0)
		return -1;

	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads the nowait clause, which has no argument: 0.
 *
 * Procedure referenced: [OMP52] 15.6 (the nowait clause).
 */
static int
read_nowait_clause(
	struct omp_reader *reader,
	const struct zc_loc *loc)
{
	struct fe_omp_clause clause;

	/* The clause is its name alone. */
	memset(&clause, 0, sizeof(clause));
	clause.kind = FE_OMP_C_NOWAIT;
	clause.loc = *loc;
	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads "hint (expr)": 0, or -1 after a diagnostic.  The value is the
 * integer constant, or 1 when it does not fit an int; only whether it is
 * zero matters.
 *
 * Procedure referenced: [OMP52] 15.1.2 (the hint clause: an integer
 * constant expression, omp_sync_hint_none being 0), 15.2 (critical).
 */
static int
read_hint_clause(
	struct omp_reader *reader,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	struct fe_expr *expr;
	uint64_t bits;
	int64_t signed_value;
	unsigned long errors_before;
	int status;

	ctx = reader->ctx;
	memset(&clause, 0, sizeof(clause));
	clause.kind = FE_OMP_C_HINT;
	clause.loc = *loc;

	/* The argument is in parentheses. */
	status = expect_open(ctx);
	if (status != 0)
		return -1;

	/* Reads the expression and takes its constant value, except in the syntax-only mode. */
	errors_before = ctx->diag->error_count;
	expr = read_expression(reader);
	if (ctx->diag->error_count != errors_before)
		return -1;

	if (ctx->options->syntax_only == 0) {
		status = fe_const_int(ctx, expr, "the hint expression", &bits);
		if (status == 0)
			return -1;

		/* A value that fits an int is kept; any other value is not zero, which is all that is asked of it. */
		signed_value = (int64_t)bits;
		if (signed_value >= -2147483647 - 1 && signed_value <= 2147483647)
			clause.value = (int)signed_value;
		else
			clause.value = 1;
	}

	clause.expr = expr;

	/* The parenthesis closes the argument. */
	status = expect_close(ctx);
	if (status != 0)
		return -1;

	push_clause(reader, &clause);

	/* The directive checks the value against its name. */
	reader->has_hint = 1;
	reader->hint_value = clause.value;
	reader->hint_loc = clause.loc;

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads a memory-order clause, which has no argument: 0, or -1 after a
 * diagnostic.
 *
 * Procedure referenced: [OMP52] 15.8.1 (the memory-order clauses), 15.8.5
 * (flush does not take relaxed).
 */
static int
read_memory_order_clause(
	struct omp_reader *reader,
	enum omp_clause_id id,
	const char *name,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	int order;

	ctx = reader->ctx;
	ZC_UNUSED_PARAMETER(name);

	/* Only one memory order may be given. */
	if (reader->memory_order_seen != 0) {
		zc_error(ctx->diag, loc, "more than one memory-order clause");
		return -1;
	}

	/* The enumerator of the clause. */
	order = FE_OMP_MO_RELAXED;
	if (id == OMP_CL_SEQ_CST)
		order = FE_OMP_MO_SEQ_CST;
	else if (id == OMP_CL_ACQ_REL)
		order = FE_OMP_MO_ACQ_REL;
	else if (id == OMP_CL_RELEASE)
		order = FE_OMP_MO_RELEASE;
	else if (id == OMP_CL_ACQUIRE)
		order = FE_OMP_MO_ACQUIRE;

	/* A flush has no relaxed form. */
	if (reader->omp->kind == FE_OMP_FLUSH && order == FE_OMP_MO_RELAXED) {
		zc_error(ctx->diag, loc, "the flush directive cannot have the relaxed memory-order clause");
		return -1;
	}

	reader->memory_order_seen = 1;
	memset(&clause, 0, sizeof(clause));
	clause.kind = FE_OMP_C_MEM_ORDER;
	clause.loc = *loc;
	clause.value = order;
	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads read, write, update or capture, which have no argument: 0, or -1
 * after a diagnostic.  The clauses make one operation clause: update with
 * capture is a capture.
 *
 * Procedure referenced: [OMP52] 15.8.2 (read, write, update), 15.8.3
 * (capture), 15.8.4 (atomic: one of read, write, update and capture; with
 * capture the atomic clause is update).
 */
static int
read_atomic_clause(
	struct omp_reader *reader,
	enum omp_clause_id id,
	const char *name,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	struct fe_omp_clause *existing;
	int operation;

	ctx = reader->ctx;

	/* The operation the clause names. */
	operation = FE_OMP_AT_UPDATE;
	if (id == OMP_CL_READ)
		operation = FE_OMP_AT_READ;
	else if (id == OMP_CL_WRITE)
		operation = FE_OMP_AT_WRITE;
	else if (id == OMP_CL_CAPTURE)
		operation = FE_OMP_AT_CAPTURE;

	/* capture is given once and goes with update only. */
	if (id == OMP_CL_CAPTURE) {
		if (reader->atomic_capture != 0) {
			zc_error(ctx->diag, loc, "clause 'capture' appears more than once");
			return -1;
		}

		if (reader->atomic_plain != 0 && reader->atomic_plain != FE_OMP_AT_UPDATE + 1) {
			zc_error(ctx->diag, loc, "'capture' cannot be combined with '%s'", atomic_op_names[reader->atomic_plain - 1]);
			return -1;
		}

		reader->atomic_capture = 1;
	} else {
		/* read, write and update are given once among them. */
		if (reader->atomic_plain != 0) {
			zc_error(ctx->diag, loc, "more than one atomic clause");
			return -1;
		}

		if (reader->atomic_capture != 0 && id != OMP_CL_UPDATE) {
			zc_error(ctx->diag, loc, "'capture' cannot be combined with '%s'", name);
			return -1;
		}

		reader->atomic_plain = operation + 1;
	}

	/* One operation clause stands for the group: the first one makes it, a second one turns it into a capture. */
	if (reader->atomic_index < 0) {
		memset(&clause, 0, sizeof(clause));
		clause.kind = FE_OMP_C_ATOMIC_OP;
		clause.loc = *loc;
		clause.value = operation;
		reader->atomic_index = (int)reader->clauses.count;
		push_clause(reader, &clause);
	} else {
		existing = zc_vec_at(&reader->clauses, (size_t)reader->atomic_index);
		existing->value = FE_OMP_AT_CAPTURE;
	}

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads "atomic_default_mem_order (seq_cst | acq_rel | relaxed)" of a
 * requires directive and records it for the atomic constructs after it:
 * 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [OMP52] 8.2 (requires: the atomic_default_mem_order
 * clauses of one program must give the same argument), 8.2.1.
 */
static int
read_requires_clause(
	struct omp_reader *reader,
	const struct zc_loc *loc)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	const struct fe_token *token;
	int index;
	int order;
	int is_name;
	int status;

	ctx = reader->ctx;
	memset(&clause, 0, sizeof(clause));
	clause.kind = FE_OMP_C_ATOMIC_DEFAULT_MEM_ORDER;
	clause.loc = *loc;

	/* The argument is in parentheses. */
	status = expect_open(ctx);
	if (status != 0)
		return -1;

	/* The argument is one of the three memory orders the clause takes. */
	token = fe_peek(&ctx->lexer, 0);
	index = -1;
	is_name = token_is_name(token);
	if (is_name != 0)
		index = word_index(requires_order_words, token->spelling);

	if (index < 0) {
		unknown_argument(ctx, token, "atomic_default_mem_order");
		return -1;
	}

	fe_advance(&ctx->lexer);

	/* The parenthesis closes the argument. */
	status = expect_close(ctx);
	if (status != 0)
		return -1;

	/* The order of the earlier requires directives may not change. */
	order = FE_OMP_MO_SEQ_CST;
	if (index == 1)
		order = FE_OMP_MO_ACQ_REL;
	else if (index == 2)
		order = FE_OMP_MO_RELAXED;

	if (ctx->omp_requires_mem_order != FE_OMP_MO_NONE && ctx->omp_requires_mem_order != order) {
		zc_error(ctx->diag, loc, "requires atomic_default_mem_order must give the same argument as before");
		return -1;
	}

	/* Later atomic constructs without a memory-order clause take this order. */
	ctx->omp_requires_mem_order = order;
	clause.value = order;
	push_clause(reader, &clause);

	/* Succeeded: the clause is read. */
	return 0;
}

/*
 * Reads the list "( a, b )" of a flush directive, when there is one: 0, or
 * -1 after a diagnostic.
 *
 * Procedure referenced: [OMP52] 15.8.5 (flush [memory-order-clause]
 * [(list)]; a memory-order clause and a list are not both allowed).
 */
static int
read_flush_list(
	struct omp_reader *reader)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;
	const struct fe_token *token;
	int is_open;
	int status;

	ctx = reader->ctx;

	/* The list is optional. */
	is_open = token_is_punct_at(ctx, 0, FE_P_LPAREN);
	if (is_open == 0)
		return 0;

	/* A flush with a memory order flushes everything, so it takes no list. */
	token = fe_peek(&ctx->lexer, 0);
	if (reader->memory_order_seen != 0) {
		zc_error(ctx->diag, &token->loc, "the flush directive cannot have both a memory-order clause and a list");
		return -1;
	}

	memset(&clause, 0, sizeof(clause));
	clause.kind = FE_OMP_C_FLUSH_LIST;
	clause.loc = token->loc;
	fe_advance(&ctx->lexer);

	/* The variables, up to and including the closing parenthesis. */
	status = read_variable_list(reader, &clause, 0);
	if (status != 0)
		return -1;

	push_clause(reader, &clause);

	/* Succeeded: the list is read. */
	return 0;
}

/*
 * Adds the clauses an atomic construct has without writing them: the memory
 * order a requires directive gave, and the update operation.
 *
 * Procedure referenced: [OMP52] 15.8.4 (when no memory-order clause is
 * given the one of atomic_default_mem_order applies, as if its argument
 * appears as a clause; without an atomic clause the construct is an
 * update).
 */
static void
add_implicit_clauses(
	struct omp_reader *reader)
{
	struct fe_ctx *ctx;
	struct fe_omp_clause clause;

	ctx = reader->ctx;

	/* Only an atomic construct has these. */
	if (reader->omp->kind != FE_OMP_ATOMIC)
		return;

	/* The memory order of requires, marked as implied. */
	if (reader->memory_order_seen == 0 && ctx->omp_requires_mem_order != FE_OMP_MO_NONE) {
		memset(&clause, 0, sizeof(clause));
		clause.kind = FE_OMP_C_MEM_ORDER;
		clause.loc = reader->omp->loc;
		clause.value = ctx->omp_requires_mem_order;
		clause.modifiers = 1;
		push_clause(reader, &clause);
	}

	/* An atomic construct without read, write, update or capture updates. */
	if (reader->atomic_index < 0) {
		memset(&clause, 0, sizeof(clause));
		clause.kind = FE_OMP_C_ATOMIC_OP;
		clause.loc = reader->omp->loc;
		clause.value = FE_OMP_AT_UPDATE;
		reader->atomic_index = (int)reader->clauses.count;
		push_clause(reader, &clause);
	}
}

/*
 * Reads the statement a construct is associated with, inside the scope of
 * the construct, into omp->body.
 *
 * A declaration, the end of the block or the end of the input after the
 * directive is an error and leaves the body empty; the tokens are left for
 * the caller.
 *
 * Procedure referenced: [OMP52] 4.3 (the associated statement is a
 * structured block, never a declaration).
 */
static void
read_associated_statement(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	const struct fe_token *token;
	int is_pending;
	int starts_declaration;
	int is_close;

	/* Without a directive of its own the next token must start a statement. */
	token = fe_peek(&ctx->lexer, 0);
	is_pending = fe_omp_pending(ctx);
	if (is_pending == 0) {
		starts_declaration = fe_is_declaration_start(ctx);
		is_close = token_is_punct_at(ctx, 0, FE_P_RBRACE);
		if (starts_declaration != 0 || is_close != 0 || token->kind == FE_T_EOF) {
			zc_error(ctx->diag, &token->loc, "expected a statement after the OpenMP directive");
			return;
		}
	}

	/* The construct has a scope of its own around its statement. */
	fe_scope_push(ctx, FE_SCOPE_BLOCK);
	omp->scope = ctx->scope;
	omp->scope_depth = ctx->scope->depth;
	ctx->omp_innermost = omp;

	/* The variables of the clauses and the loop variable are the construct's own inside its statement. */
	fe_omp_declare_shadows(ctx, omp);

	/* sections reads its sections; every other construct reads one statement. */
	if (omp->kind == FE_OMP_SECTIONS || omp->kind == FE_OMP_PARALLEL_SECTIONS) {
		read_sections_body(ctx, omp);
	} else {
		ctx->omp_statement_place = FE_OMP_AS_BODY;
		omp->body = fe_parse_statement(ctx);
	}

	/* The construct is closed. */
	ctx->omp_innermost = omp->parent;
	fe_scope_pop(ctx);
}

/*
 * Makes the statement of a section directive of sections, placed at loc.
 */
static struct fe_stmt *
make_section(
	struct fe_ctx *ctx,
	struct fe_omp *sections,
	const struct zc_loc *loc)
{
	struct fe_omp *section;
	struct fe_stmt *stmt;

	/* The section is an unscoped construct inside the sections construct. */
	section = zc_arena_alloc(&ctx->arena, sizeof(*section), 8);
	section->kind = FE_OMP_SECTION;
	section->loc = *loc;
	section->place = FE_OMP_AS_BODY;
	section->parent = sections;
	section->scope_depth = sections->scope_depth;

	stmt = fe_stmt_new(ctx, FE_S_OMP, loc);
	stmt->omp = section;
	section->stmt = stmt;

	/* Succeeded: the statement of the section. */
	return stmt;
}

/*
 * Reads the block of a sections construct, "{ [section] seq [section seq]... }",
 * into omp->body: one FE_S_OMP statement of kind section for each sequence
 * (the first sequence needs no directive).
 *
 * Procedure referenced: [OMP52] 11.3 (sections: a structured block of
 * structured block sequences, each after a section directive except the
 * first), 4.3 (a sequence may be empty).
 */
static void
read_sections_body(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	struct fe_lexer_saved saved;
	struct fe_stmt *block;
	struct fe_stmt *section_stmt;
	struct fe_stmt *sequence;
	struct fe_stmt **items;
	struct fe_scope_record *record;
	struct fe_pragma *pragma;
	const struct fe_token *token;
	struct zc_vec sections;
	struct zc_loc block_loc;
	struct zc_loc section_loc;
	unsigned count;
	unsigned index;
	int is_open;
	int is_section;
	int is_first;

	/* The block must be written in braces. */
	token = fe_peek(&ctx->lexer, 0);
	is_open = token_is_punct_at(ctx, 0, FE_P_LBRACE);
	if (is_open == 0) {
		zc_error(ctx->diag, &token->loc, "expected '{' after the sections directive");
		ctx->omp_statement_place = FE_OMP_AS_BODY;
		omp->body = fe_parse_statement(ctx);
		return;
	}

	block_loc = token->loc;
	fe_advance(&ctx->lexer);
	block = fe_stmt_new(ctx, FE_S_COMPOUND, &block_loc);
	record = zc_arena_alloc(&ctx->arena, sizeof(*record), 8);
	block->scope = record;
	zc_vec_init(&sections, sizeof(struct fe_stmt *));
	is_first = 1;

	/* Reads the sections up to the closing brace. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			break;

		pragma = first_unclaimed_omp(token);
		is_section = 0;
		if (pragma != NULL)
			is_section = pragma_is_section(pragma);

		/* The closing brace ends the block, unless a directive written before it is part of the last sequence. */
		if (pragma == NULL && token->kind == FE_T_PUNCT && token->punct == FE_P_RBRACE)
			break;

		/* A section directive starts a section; the first sequence has none. */
		if (is_section != 0) {
			section_loc = pragma->loc;
			fe_pragma_claim(&ctx->lexer, pragma);
			fe_lexer_push_array(&ctx->lexer, pragma->tokens, pragma->token_count, &pragma->end_loc, &saved);
			fe_advance(&ctx->lexer);

			/* Nothing may follow the directive name. */
			token = fe_peek(&ctx->lexer, 0);
			if (token->kind != FE_T_EOF)
				zc_error(ctx->diag, &token->loc, "extra tokens after the OpenMP directive");

			fe_lexer_pop(&ctx->lexer, &saved);
		} else if (is_first != 0) {
			section_loc = token->loc;
		} else {
			break;
		}

		is_first = 0;

		/* The sequence is read as the body of a section construct. */
		section_stmt = make_section(ctx, omp, &section_loc);
		ctx->omp_innermost = section_stmt->omp;
		sequence = fe_parse_block_sequence(ctx, &section_loc);
		ctx->omp_innermost = omp;
		section_stmt->omp->body = sequence;
		section_stmt->body = sequence;
		*(struct fe_stmt **)zc_vec_push(&sections) = section_stmt;
	}

	/* The sections move into the arena, where the tree keeps them. */
	count = (unsigned)sections.count;
	if (count != 0) {
		items = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(*items), 8);
		for (index = 0; index < count; index++)
			items[index] = *(struct fe_stmt **)zc_vec_at(&sections, index);

		block->items = items;
		block->item_count = count;
	}

	zc_vec_free(&sections);

	/* The closing brace ends the block. */
	fe_expect_punct(&ctx->lexer, FE_P_RBRACE, "the sections block");
	omp->body = block;
}

/*
 * Appends the S-expression of one clause.
 */
static void
dump_clause(
	const struct fe_omp_clause *clause,
	struct zc_buf *out)
{
	/* Each kind has its own form. */
	switch (clause->kind) {
	case FE_OMP_C_IF:
		zc_buf_puts(out, "(if ");
		if (clause->modifiers != 0)
			zc_buf_puts(out, "parallel: ");

		fe_expr_dump(clause->expr, out);
		zc_buf_putc(out, ')');
		break;
	case FE_OMP_C_NUM_THREADS:
		zc_buf_puts(out, "(num_threads ");
		fe_expr_dump(clause->expr, out);
		zc_buf_putc(out, ')');
		break;
	case FE_OMP_C_FILTER:
		zc_buf_puts(out, "(filter ");
		fe_expr_dump(clause->expr, out);
		zc_buf_putc(out, ')');
		break;
	case FE_OMP_C_DEFAULT:
		zc_buf_puts(out, "(default ");
		if (clause->value >= FE_OMP_DEF_SHARED && clause->value <= FE_OMP_DEF_FIRSTPRIVATE)
			zc_buf_puts(out, default_words[clause->value - FE_OMP_DEF_SHARED]);
		else
			zc_buf_putc(out, '?');

		zc_buf_putc(out, ')');
		break;
	case FE_OMP_C_PRIVATE:
		zc_buf_puts(out, "(private");
		dump_names(clause, out);
		break;
	case FE_OMP_C_FIRSTPRIVATE:
		zc_buf_puts(out, "(firstprivate");
		dump_names(clause, out);
		break;
	case FE_OMP_C_LASTPRIVATE:
		zc_buf_puts(out, "(lastprivate");
		dump_names(clause, out);
		break;
	case FE_OMP_C_SHARED:
		zc_buf_puts(out, "(shared");
		dump_names(clause, out);
		break;
	case FE_OMP_C_FLUSH_LIST:
		zc_buf_puts(out, "(flush");
		dump_names(clause, out);
		break;
	case FE_OMP_C_REDUCTION:
		zc_buf_puts(out, "(reduction ");
		if ((unsigned)clause->value < ZC_COUNTOF(reduction_names))
			zc_buf_puts(out, reduction_names[clause->value]);
		else
			zc_buf_putc(out, '?');

		dump_names(clause, out);
		break;
	case FE_OMP_C_PROC_BIND:
		zc_buf_puts(out, "(proc_bind ");
		if ((unsigned)clause->value < ZC_COUNTOF(proc_bind_words) - 1)
			zc_buf_puts(out, proc_bind_words[clause->value]);
		else
			zc_buf_putc(out, '?');

		zc_buf_putc(out, ')');
		break;
	case FE_OMP_C_SCHEDULE:
		zc_buf_puts(out, "(schedule ");
		if ((unsigned)clause->value < ZC_COUNTOF(sched_names) - 1)
			zc_buf_puts(out, sched_names[clause->value]);
		else
			zc_buf_putc(out, '?');

		if ((clause->modifiers & FE_OMP_SCHED_MONOTONIC) != 0)
			zc_buf_puts(out, " monotonic");

		if ((clause->modifiers & FE_OMP_SCHED_NONMONOTONIC) != 0)
			zc_buf_puts(out, " nonmonotonic");

		if (clause->expr != NULL) {
			zc_buf_putc(out, ' ');
			fe_expr_dump(clause->expr, out);
		}

		zc_buf_putc(out, ')');
		break;
	case FE_OMP_C_ORDER:
		zc_buf_puts(out, "(order ");
		if (clause->modifiers == 1)
			zc_buf_puts(out, "reproducible ");
		else if (clause->modifiers == 2)
			zc_buf_puts(out, "unconstrained ");

		zc_buf_puts(out, "concurrent)");
		break;
	case FE_OMP_C_NOWAIT:
		zc_buf_puts(out, "(nowait)");
		break;
	case FE_OMP_C_HINT:
		zc_buf_printf(out, "(hint %d)", clause->value);
		break;
	case FE_OMP_C_MEM_ORDER:
		zc_buf_puts(out, "(mem_order ");
		if ((unsigned)clause->value < ZC_COUNTOF(memory_order_names))
			zc_buf_puts(out, memory_order_names[clause->value]);
		else
			zc_buf_putc(out, '?');

		if (clause->modifiers != 0)
			zc_buf_puts(out, " implicit");

		zc_buf_putc(out, ')');
		break;
	case FE_OMP_C_ATOMIC_OP:
		zc_buf_puts(out, "(atomic ");
		if ((unsigned)clause->value < ZC_COUNTOF(atomic_op_names))
			zc_buf_puts(out, atomic_op_names[clause->value]);
		else
			zc_buf_putc(out, '?');

		zc_buf_putc(out, ')');
		break;
	case FE_OMP_C_ATOMIC_DEFAULT_MEM_ORDER:
		zc_buf_puts(out, "(atomic_default_mem_order ");
		if ((unsigned)clause->value < ZC_COUNTOF(memory_order_names))
			zc_buf_puts(out, memory_order_names[clause->value]);
		else
			zc_buf_putc(out, '?');

		zc_buf_putc(out, ')');
		break;
	default:
		zc_buf_puts(out, "(unknown)");
		break;
	}
}

/*
 * Appends the names of the items of a clause, each after a space, and the
 * closing parenthesis.
 */
static void
dump_names(
	const struct fe_omp_clause *clause,
	struct zc_buf *out)
{
	unsigned index;

	/* The names in source order. */
	for (index = 0; index < clause->item_count; index++) {
		zc_buf_putc(out, ' ');
		zc_buf_puts(out, clause->items[index].name);
	}

	zc_buf_putc(out, ')');
}

/*
 * Tells whether a clause of this kind gives its variables a symbol of
 * their own in the construct: 1 or 0.
 */
static int
clause_privatizes(
	enum fe_omp_clause_kind kind)
{
	/* private, firstprivate, lastprivate and reduction make a copy for the construct. */
	if (kind == FE_OMP_C_PRIVATE || kind == FE_OMP_C_FIRSTPRIVATE ||
	    kind == FE_OMP_C_LASTPRIVATE || kind == FE_OMP_C_REDUCTION)
		return 1;

	/* The other clauses do not. */
	return 0;
}

/*
 * Declares in the scope of omp a new automatic variable that stands for
 * original inside the construct and returns it.  ctx->scope is the scope
 * of omp.
 *
 * Procedure referenced: [OMP52] 5.4.3 (private: a new list item of the
 * same type is created for each task), 5.4.4 (firstprivate), 5.4.5
 * (lastprivate) and 5.5.8 (reduction): the copy has the type of the
 * original and is a variable of the construct's own.
 */
static struct fe_symbol *
declare_shadow(
	struct fe_ctx *ctx,
	struct fe_omp *omp,
	struct fe_symbol *original,
	const struct zc_loc *loc)
{
	struct fe_symbol *shadow;

	/* The shadow is declared as a local variable of the type of the original: the qualifiers stay, the storage is automatic. */
	shadow = fe_scope_declare(ctx, original->name, FE_SYM_OBJECT, loc);
	shadow->type = original->type;
	shadow->alignas = original->alignas;
	shadow->storage = FE_SC_NONE;
	shadow->linkage = FE_LINK_NONE;
	shadow->defined = 1;
	shadow->is_thread_local = 0;

	/* The construct keeps the symbols it declared. */
	fe_omp_symbols_add(ctx, &omp->own, shadow);

	/* Succeeded: the shadow. */
	return shadow;
}

/*
 * Declares the shadow of the iteration variable of a loop construct whose
 * statement starts with "for ( IDENT =", unless a clause made one, and
 * reports a threadprivate iteration variable.
 *
 * Procedure referenced: [OMP52] 5.1.1 (the iteration variable of a loop
 * associated with a loop construct is predetermined private), 4.4.1 (the
 * iteration variable may not be threadprivate; printed pages 85 to 90).
 */
static void
declare_loop_shadow(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	const struct fe_token *token;
	struct fe_symbol *current;
	struct fe_symbol *symbol;
	const char *name;
	struct zc_loc loc;
	int is_open;
	int is_assign;

	/* Only the form "for ( IDENT =" declares a shadow: anything else is a declaration in the init or not a canonical loop. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_KEYWORD || token->keyword != FE_KW_FOR)
		return;

	/* A directive that stands before the loop makes the loop its own construct's. */
	if (first_unclaimed_omp(token) != NULL)
		return;

	is_open = token_is_punct_at(ctx, 1, FE_P_LPAREN);
	if (is_open == 0)
		return;

	token = fe_peek(&ctx->lexer, 2);
	if (token->kind != FE_T_IDENT)
		return;

	name = token->spelling;
	loc = token->loc;
	is_assign = token_is_punct_at(ctx, 3, FE_P_ASSIGN);
	if (is_assign == 0)
		return;

	/* A clause already gave the variable a shadow of the construct. */
	current = fe_scope_lookup_current(ctx, name);
	if (current != NULL && fe_omp_symbols_has(&omp->own, current) != 0)
		return;

	/* What the name means outside the construct must be a variable; sema and the loop check report the rest. */
	symbol = fe_scope_lookup(ctx, name);
	if (symbol == NULL || symbol->kind != FE_SYM_OBJECT)
		return;

	/* A threadprivate variable is predetermined threadprivate, so it cannot be the iteration variable. */
	if (symbol->is_thread_local != 0) {
		zc_error(ctx->diag, &loc, "the loop iteration variable '%s' cannot be threadprivate", name);
		return;
	}

	/* The iteration variable is private to the construct. */
	declare_shadow(ctx, omp, symbol, &loc);
}

/*
 * Declares the shadows of the clause variables and of the loop variable.
 *
 * Procedure referenced: [OMP52] 5.1.1 (predetermined: a threadprivate
 * variable and the iteration variable of an associated loop), 5.4.3 to
 * 5.4.5 and 5.5.8 (the clauses that make a variable private to the
 * construct).
 */
void
fe_omp_declare_shadows(
	struct fe_ctx *ctx,
	struct fe_omp *omp)
{
	struct fe_omp_clause *clause;
	struct fe_omp_item *item;
	struct fe_symbol *current;
	unsigned clause_index;
	unsigned item_index;
	int privatizes;

	/* A section has no scope of its own and nothing to declare. */
	if (omp->scope == NULL)
		return;

	/* The clauses in source order: each variable gets one shadow, however many clauses name it. */
	for (clause_index = 0; clause_index < omp->clause_count; clause_index++) {
		clause = &omp->clauses[clause_index];
		privatizes = clause_privatizes(clause->kind);
		if (privatizes == 0)
			continue;

		for (item_index = 0; item_index < clause->item_count; item_index++) {
			item = &clause->items[item_index];
			if (item->original == NULL || item->original->kind != FE_SYM_OBJECT)
				continue;

			/* A threadprivate variable is predetermined and has no copy (the clause is an error that a later pass reports). */
			if (item->original->is_thread_local != 0)
				continue;

			/* firstprivate and lastprivate of one variable share the shadow. */
			current = fe_scope_lookup_current(ctx, item->name);
			if (current != NULL && fe_omp_symbols_has(&omp->own, current) != 0) {
				item->shadow = current;
				continue;
			}

			item->shadow = declare_shadow(ctx, omp, item->original, &item->loc);
		}
	}

	/* The iteration variable of a loop construct. */
	if (omp->kind == FE_OMP_FOR || omp->kind == FE_OMP_PARALLEL_FOR)
		declare_loop_shadow(ctx, omp);
}

/*
 * Tells whether a data-sharing clause of omp lists symbol, as the
 * variable or as the shadow the clause made: 1 or 0.
 */
static int
clause_lists_symbol(
	const struct fe_omp *omp,
	const struct fe_symbol *symbol)
{
	const struct fe_omp_clause *clause;
	const struct fe_omp_item *item;
	unsigned clause_index;
	unsigned item_index;

	/* private, firstprivate, lastprivate, reduction and shared name variables. */
	for (clause_index = 0; clause_index < omp->clause_count; clause_index++) {
		clause = &omp->clauses[clause_index];
		if (clause_privatizes(clause->kind) == 0 && clause->kind != FE_OMP_C_SHARED)
			continue;

		for (item_index = 0; item_index < clause->item_count; item_index++) {
			item = &clause->items[item_index];
			if (item->original == symbol || item->shadow == symbol)
				return 1;
		}
	}

	/* No clause lists it. */
	return 0;
}

/*
 * Returns the argument of the default clause of omp, or
 * FE_OMP_DEF_NONE_GIVEN.
 */
static int
default_argument(
	const struct fe_omp *omp)
{
	unsigned index;

	/* The first default clause decides (a second one is an error already). */
	for (index = 0; index < omp->clause_count; index++) {
		if (omp->clauses[index].kind == FE_OMP_C_DEFAULT)
			return omp->clauses[index].value;
	}

	/* No default clause. */
	return FE_OMP_DEF_NONE_GIVEN;
}

/*
 * Returns the outermost construct that is open inside the scope of depth
 * decl_depth and inside done (NULL: inside no construct), or NULL when
 * there is none.  A construct without a scope (a section) does not count.
 */
static struct fe_omp *
outermost_unbound(
	struct fe_omp *innermost,
	const struct fe_omp *done,
	unsigned decl_depth)
{
	struct fe_omp *construct;
	struct fe_omp *found;

	/* Walks outward from the innermost construct, remembering the last one that counts. */
	found = NULL;
	for (construct = innermost; construct != NULL && construct != done; construct = construct->parent) {
		if (construct->scope == NULL)
			continue;

		/* The scopes get shallower outward: from the one that declared the variable on, the constructs are outside its scope. */
		if (construct->scope_depth <= decl_depth)
			break;

		found = construct;
	}

	/* Succeeded: the outermost one, or none. */
	return found;
}

/*
 * Binds a looked-up name through the open constructs.
 *
 * Procedure referenced: [OMP52] 5.1.1 (a variable referenced in a
 * construct that is neither predetermined nor listed has the attribute
 * default gives, or is shared), 5.4.1 (default(none) needs every
 * reference to be listed; default(private) and default(firstprivate) may
 * not apply to a variable with static storage at file scope).
 */
struct fe_symbol *
fe_omp_bind_implicit(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	const struct zc_loc *loc)
{
	struct fe_omp *construct;
	struct fe_omp *done;
	struct fe_scope *decl_scope;
	struct fe_scope *saved;
	struct fe_symbol *found;
	struct fe_symbol *current;
	struct fe_symbol *shadow;
	unsigned decl_depth;
	int argument;
	int is_static_outside;

	/* Without openmp, outside every construct or for a name that is not a variable there is nothing to bind. */
	if (ctx->options->openmp == 0 || ctx->omp_innermost == NULL)
		return symbol;

	if (symbol == NULL || symbol->kind != FE_SYM_OBJECT)
		return symbol;

	/* The caller passes the symbol it just looked up. */
	found = fe_scope_lookup_scope(ctx, symbol->name, &decl_scope);
	if (found != symbol || decl_scope == NULL)
		zc_internal_error(__FILE__, __LINE__, "the symbol to bind is not the one in scope");

	decl_depth = decl_scope->depth;

	/* From the outermost construct inside the scope of the variable to the innermost, the binding is passed on or replaced. */
	current = symbol;
	done = NULL;
	for (;;) {
		construct = outermost_unbound(ctx->omp_innermost, done, decl_depth);
		if (construct == NULL)
			break;

		done = construct;

		/* A threadprivate variable is the same variable in every thread. */
		if (current->is_thread_local != 0)
			continue;

		/* A variable listed in a data-sharing clause of the construct is bound by the clause, not by default. */
		if (clause_lists_symbol(construct, current) != 0)
			continue;

		argument = default_argument(construct);
		if (argument == FE_OMP_DEF_PRIVATE || argument == FE_OMP_DEF_FIRSTPRIVATE) {
			/* A variable of static storage at file scope has to be listed. */
			is_static_outside = 0;
			if (decl_depth == 0 || current->linkage != FE_LINK_NONE)
				is_static_outside = 1;

			if (is_static_outside != 0) {
				if (fe_omp_symbols_has(&construct->none_reported, current) == 0) {
					zc_error(ctx->diag, loc, "'%s' must be listed in a data-sharing clause on a construct with default(%s)",
						 current->name, argument == FE_OMP_DEF_PRIVATE ? "private" : "firstprivate");
					fe_omp_symbols_add(ctx, &construct->none_reported, current);
				}

				continue;
			}

			/* The copy is declared in the construct's scope, though the scope of the use is deeper. */
			saved = ctx->scope;
			ctx->scope = construct->scope;
			shadow = declare_shadow(ctx, construct, current, loc);
			ctx->scope = saved;
			if (argument == FE_OMP_DEF_FIRSTPRIVATE)
				fe_omp_symbols_add(ctx, &construct->implicit_firstprivate, shadow);

			current = shadow;
			continue;
		}

		/* default(none): every reference must be listed, and a symbol is reported once. */
		if (argument == FE_OMP_DEF_NONE) {
			if (fe_omp_symbols_has(&construct->none_reported, current) == 0) {
				zc_error(ctx->diag, loc, "'%s' must have a data-sharing attribute on a construct with default(none)", current->name);
				fe_omp_symbols_add(ctx, &construct->none_reported, current);
			}
		}

		/* default(shared) and no default clause leave the binding as it is. */
	}

	/* Succeeded: the innermost binding. */
	return current;
}

/*
 * Reads the next loop of a collapse nest.
 */
struct fe_stmt *
fe_omp_collapse_body(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}
