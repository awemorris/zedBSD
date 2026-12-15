/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The OpenMP directives of the C front end: the syntax tree of a construct
 * and its clauses, the data-sharing decisions, the canonical loop, and the
 * passes that read, split, check and translate them.
 *
 * Everything here works only with fe_options.openmp; without it no
 * "#pragma omp" line reaches the front end and nothing here is called.
 * A directive is read at the entry of a statement, a block item or an
 * external declaration from the pragma attached to the current token
 * (struct fe_pragma), with its tokens pushed on the token source
 * (fe_lexer_push_array), so clause expressions are parsed as C
 * expressions in the scope outside the construct.  The construct then
 * opens a scope of its own, declares the shadows of its private variables
 * there, reads its associated statement with fe_parse_statement and, after
 * it, runs fe_omp_finish: the canonical loop check, the split of combined
 * constructs, the data-sharing checks, the references and the placement
 * checks, in that order.
 *
 * The diagnostics, word for word (a %s is a directive, clause, modifier,
 * argument or variable name):
 *
 * The token source:
 *  error   "OpenMP directive cannot appear here"
 *  warning "pragma ignored here"
 * Reading directives and clauses:
 *  error   "expected an OpenMP directive name"
 *  error   "unknown OpenMP directive '%s'"
 *  error   "OpenMP directive '%s' is not supported"
 *  error   "OpenMP directive '%s' cannot appear at file scope"
 *  error   "the requires directive must appear at file scope"
 *  error   "the section directive must appear inside a sections construct"
 *  error   "OpenMP clause '%s' is not supported"
 *  error   "clause '%s' cannot appear on directive '%s'"
 *  error   "clause '%s' appears more than once"
 *  error   "more than one memory-order clause"
 *  error   "more than one atomic clause"
 *  error   "'capture' cannot be combined with '%s'"
 *  error   "extra tokens after the OpenMP directive"
 *  error   "expected a statement after the OpenMP directive"
 *  error   "expected '{' after the sections directive"
 *  error   "'%s' is not a variable"
 *  error   "OpenMP clause '%s' with the '%s' modifier is not supported"
 *  error   "unknown reduction identifier '%s'"
 *  error   "OpenMP clause 'reduction' with an array section is not supported"
 *  error   "if clause modifier '%s' is not allowed here"
 *  error   "the argument of '%s' must have integer type"
 *  error   "the argument of '%s' must be positive"
 *  error   "unknown argument '%s' for clause '%s'"
 *  error   "monotonic and nonmonotonic cannot both be given"
 *  error   "a chunk size cannot be given with schedule(%s)"
 *  error   "a critical construct with a hint must have a name"
 *  error   "the flush directive cannot have the relaxed memory-order clause"
 *  error   "the flush directive cannot have both a memory-order clause and a list"
 *  error   "requires atomic_default_mem_order must give the same argument as before"
 * Shadows and implicit data-sharing:
 *  error   "the loop iteration variable '%s' cannot be threadprivate"
 *  error   "'%s' must be listed in a data-sharing clause on a construct with default(%s)"
 *  error   "'%s' must have a data-sharing attribute on a construct with default(none)"
 * The split of combined constructs and the data-sharing checks:
 *  error   "'nowait' cannot appear on '%s'"
 *  error   "'%s' appears in more than one data-sharing clause"
 *  error   "'%s' is threadprivate and cannot appear in a '%s' clause"
 *  error   "the loop iteration variable '%s' cannot appear in a '%s' clause"
 *  error   "'%s' has a const-qualified type and cannot appear in a '%s' clause"
 *  error   "'%s' has an incomplete type and cannot appear in a '%s' clause"
 *  error   "OpenMP clause '%s' with a variably modified type is not supported"
 *  error   "OpenMP clause 'reduction' with an array is not supported"
 *  error   "reduction identifier '%s' cannot be used with the type of '%s'"
 *  error   "'%s' is private in the enclosing parallel region and cannot appear in a '%s' clause"
 *  error   "'%s' must be shared in the enclosing parallel region"
 * The canonical loop:
 *  error   "the '%s' directive must be followed by a for loop"
 *  error   "the init of a canonical loop must have the form 'var = lb'"
 *  error   "the loop variable of a canonical loop must have an integer or pointer type"
 *  error   "the loop variable of a canonical loop must point to a complete object type"
 *  error   "an OpenMP loop variable of a _Bool, enumerated or bit-precise type is not supported"
 *  error   "the test of a canonical loop must compare the loop variable with '<', '<=', '>', '>=' or '!='"
 *  error   "the bound of a canonical loop must point to the same type as the loop variable"
 *  error   "the increment of a canonical loop must have the form ++, --, +=, -= or 'var = var + incr'"
 *  error   "with '!=' in the test, the increment of a canonical loop must be 1 or -1"
 *  error   "the increment of a canonical loop must move the loop variable toward the bound"
 * Placement, nesting, structured blocks and atomic forms:
 *  error   "a stand-alone directive cannot be used as a substatement or after a label"
 *  error   "a '%s' region cannot be closely nested inside a '%s' region"
 *  error   "a critical construct cannot be nested inside a critical construct with the same name"
 *  error   "a return statement cannot leave an OpenMP structured block"
 *  error   "a break statement cannot leave an OpenMP structured block"
 *  error   "a continue statement cannot leave an OpenMP structured block"
 *  error   "a break statement cannot terminate the loop of a '%s' construct"
 *  error   "a case or default label of an enclosing switch cannot be inside an OpenMP structured block"
 *  error   "a goto statement cannot jump into or out of an OpenMP structured block"
 *  error   "va_start cannot be used inside a parallel region"
 *  error   "OpenMP runtime routines cannot be called in a region with order(concurrent)"
 *  error   "a '%s' construct cannot be encountered inside a region with order(concurrent)"
 *  error   "an atomic read cannot have the release memory-order clause"
 *  error   "an atomic write cannot have the acquire memory-order clause"
 *  error   "the x of an atomic construct must be an lvalue of scalar type"
 *  error   "the expression of an atomic construct must not access x"
 *  error   "OpenMP atomic compare forms are not supported"
 *  error   "OpenMP atomic capture with a write is not supported"
 *  error   "OpenMP atomic on a bit-field or a bit-precise integer is not supported"
 *  error   "the statement of an atomic %s construct must have the form %s"
 * The translation to IR:
 *  error   "OpenMP constructs are not supported yet"
 *    (also the error of an FE_S_OMP statement before the translation is
 *    written)
 *
 * The atomic clause and memory-order clause pairs [OMP52] 15.8.4 forbids
 * (Restrictions, printed page 313): a read with release, a write with
 * acquire.  A capture or compare clause needs the update atomic clause;
 * then the statement must have the update-capture form (capture), the
 * conditional-update form (compare) or the conditional-update-capture
 * form (both); read and write need the read and write forms.  weak and
 * fail need an atomic conditional update.  The compare forms, weak and
 * fail are not supported.  An effective memory order from "requires
 * atomic_default_mem_order" (seq_cst, acq_rel or relaxed) never meets
 * these restrictions: acq_rel is lowered as acquire for a read and as
 * release for a write.
 */

#ifndef ZCC_FE_FE_OMP_H
#define ZCC_FE_FE_OMP_H

#include <stdint.h>

#include "lib/zc.h"
#include "fe/fe.h"

/*
 * The OpenMP constructs and directives.
 *
 * Procedure referenced: [OMP52] 10.1 parallel, 11.5 for, 11.3 sections and
 * section, 11.1 single, 10.5 masked (master is its deprecated synonym),
 * 15.2 critical, 15.8.4 atomic, 15.3.1 barrier, 15.8.5 flush, 17.3 the
 * combined names, 8.2 requires; 5.2 threadprivate and 15.10 ordered are
 * named only so that the error says "not supported".
 */
enum fe_omp_kind {
	FE_OMP_PARALLEL, FE_OMP_FOR, FE_OMP_SECTIONS, FE_OMP_SECTION, FE_OMP_SINGLE,
	FE_OMP_MASTER, FE_OMP_MASKED, FE_OMP_CRITICAL, FE_OMP_ATOMIC, FE_OMP_BARRIER,
	FE_OMP_FLUSH, FE_OMP_PARALLEL_FOR, FE_OMP_PARALLEL_SECTIONS, FE_OMP_PARALLEL_MASKED,
	FE_OMP_REQUIRES,
	FE_OMP_THREADPRIVATE, FE_OMP_ORDERED	/* not supported yet: named so that the error says "not supported" */
};

/*
 * Where a directive stood; the placement checks read it.  fe_ctx keeps
 * the value of the next statement in omp_statement_place.
 *
 * Procedure referenced: [OMP52] 3.1 (a stand-alone directive may not be
 * used in place of a substatement of a selection or iteration statement,
 * nor after a label).
 */
enum fe_omp_place {
	FE_OMP_AS_SUBSTATEMENT,	/* 0: a substatement of a selection or iteration statement (if, else, switch, while, do, for body) */
	FE_OMP_AT_BLOCK_ITEM,	/* a block item's place */
	FE_OMP_AS_BODY,		/* the associated statement of a construct */
	FE_OMP_AFTER_LABEL,	/* the statement of a label, case or default */
	FE_OMP_AT_FILE		/* an external declaration's place */
};

/*
 * The clauses.  Procedure referenced: [OMP52] 3.4 if, 10.1.2 num_threads,
 * 5.4.1 default, 5.4.3 private, 5.4.4 firstprivate, 5.4.5 lastprivate,
 * 5.4.2 shared, 5.5.8 reduction, 10.1.4 proc_bind, 11.5.3 schedule, 15.6
 * nowait, 10.3 order, 10.5.1 filter, 15.1.2 hint, 15.8.1 memory order,
 * 15.8.2 and 15.8.3 the atomic clauses, 15.8.5 the flush list, 8.2.1
 * atomic_default_mem_order; 5.7.1 copyin, 5.7.2 copyprivate, 4.4.3
 * collapse and 4.4.4 ordered are not supported yet.
 */
enum fe_omp_clause_kind {
	FE_OMP_C_IF, FE_OMP_C_NUM_THREADS, FE_OMP_C_DEFAULT, FE_OMP_C_PRIVATE,
	FE_OMP_C_FIRSTPRIVATE, FE_OMP_C_LASTPRIVATE, FE_OMP_C_SHARED, FE_OMP_C_REDUCTION,
	FE_OMP_C_PROC_BIND, FE_OMP_C_SCHEDULE, FE_OMP_C_NOWAIT, FE_OMP_C_ORDER,
	FE_OMP_C_FILTER, FE_OMP_C_HINT, FE_OMP_C_MEM_ORDER, FE_OMP_C_ATOMIC_OP,
	FE_OMP_C_FLUSH_LIST, FE_OMP_C_ATOMIC_DEFAULT_MEM_ORDER,
	FE_OMP_C_COPYIN, FE_OMP_C_COPYPRIVATE, FE_OMP_C_COLLAPSE, FE_OMP_C_ORDERED	/* not supported yet */
};

/* The argument of default ([OMP52] 5.4.1). */
enum fe_omp_default {
	FE_OMP_DEF_NONE_GIVEN,	/* no default clause */
	FE_OMP_DEF_SHARED,
	FE_OMP_DEF_NONE,
	FE_OMP_DEF_PRIVATE,
	FE_OMP_DEF_FIRSTPRIVATE
};

/*
 * The values below are the front end's own; the translation maps them:
 *  - proc_bind: PRIMARY and MASTER to 2, CLOSE to 3, SPREAD to 4 (the
 *    omp_proc_bind_t values, [OMP52] 18.3.1) shifted by
 *    IR_OMP_F_PROC_BIND_SHIFT into the region's flags; no clause is 0.
 *  - schedule: STATIC to OM_SCHED_STATIC (1), DYNAMIC to 2, GUIDED to 3,
 *    AUTO to 4, RUNTIME to 5 (each kind plus 1); FE_OMP_SCHED_MONOTONIC
 *    (0x1) to OM_SCHED_MONOTONIC (0x100), FE_OMP_SCHED_NONMONOTONIC (0x2)
 *    to OM_SCHED_NONMONOTONIC (0x200).
 *  - reduction: ADD, SUB, MUL to OM_OP_ADD, SUB, MUL; AND, OR, XOR to
 *    OM_OP_AND, OR, XOR; LAND, LOR to OM_OP_LAND, LOR; MAX, MIN to
 *    OM_OP_MAX, MIN.
 *  - memory order: SEQ_CST, ACQ_REL, RELEASE, ACQUIRE, RELAXED to the
 *    ir_memory_order of the same name.
 */

/* The argument of proc_bind ([OMP52] 10.1.4; master is the deprecated spelling of primary). */
enum fe_omp_proc_bind {
	FE_OMP_PB_PRIMARY,
	FE_OMP_PB_MASTER,
	FE_OMP_PB_CLOSE,
	FE_OMP_PB_SPREAD
};

/* The kind of schedule ([OMP52] 11.5.3). */
enum fe_omp_sched {
	FE_OMP_SCHED_STATIC,
	FE_OMP_SCHED_DYNAMIC,
	FE_OMP_SCHED_GUIDED,
	FE_OMP_SCHED_AUTO,
	FE_OMP_SCHED_RUNTIME
};

/* The modifiers of schedule, in fe_omp_clause.modifiers ([OMP52] 11.5.3). */
#define FE_OMP_SCHED_MONOTONIC		0x1U
#define FE_OMP_SCHED_NONMONOTONIC	0x2U

/* A memory order ([OMP52] 15.8.1); NONE means no clause. */
enum fe_omp_mem_order {
	FE_OMP_MO_NONE,
	FE_OMP_MO_SEQ_CST,
	FE_OMP_MO_ACQ_REL,
	FE_OMP_MO_RELEASE,
	FE_OMP_MO_ACQUIRE,
	FE_OMP_MO_RELAXED
};

/*
 * The atomic operation ([OMP52] 15.8.2, 15.8.3, 4.3.1.3).  A capture
 * clause gives FE_OMP_AT_CAPTURE.
 */
enum fe_omp_atomic_op {
	FE_OMP_AT_UPDATE,
	FE_OMP_AT_READ,
	FE_OMP_AT_WRITE,
	FE_OMP_AT_CAPTURE,
	FE_OMP_AT_CAPTURE_WRITE	/* reserved: a capture whose statement writes x (v = x = expr; { v = x; x = expr; }); not made yet, such a statement is an error */
};

/* The reduction identifiers of C ([OMP52] 5.5.3, Table 5.1). */
enum fe_omp_red_op {
	FE_OMP_RED_ADD, FE_OMP_RED_SUB, FE_OMP_RED_MUL, FE_OMP_RED_AND, FE_OMP_RED_OR,
	FE_OMP_RED_XOR, FE_OMP_RED_LAND, FE_OMP_RED_LOR, FE_OMP_RED_MAX, FE_OMP_RED_MIN
};

/* The data-sharing attribute a symbol has on one leaf construct ([OMP52] 5.1). */
enum fe_omp_ds {
	FE_OMP_DS_SHARED, FE_OMP_DS_PRIVATE, FE_OMP_DS_FIRSTPRIVATE, FE_OMP_DS_LASTPRIVATE,
	FE_OMP_DS_FIRSTLASTPRIVATE, FE_OMP_DS_REDUCTION, FE_OMP_DS_THREADPRIVATE
};

/*
 * One variable of a clause's list (arena).
 */
struct fe_omp_item {
	const char *name;		/* interned */
	struct zc_loc loc;
	struct fe_symbol *original;	/* what the name meant outside the construct (after the implicit binding of the enclosing constructs) */
	struct fe_symbol *shadow;	/* the construct's own symbol for it, NULL for shared and for the items that make none */
	unsigned original_depth;	/* the depth of the scope that declared original, read when the clause was read (the scopes are closed when the checks run) */
};

/*
 * One clause (arena).
 */
struct fe_omp_clause {
	enum fe_omp_clause_kind kind;
	struct zc_loc loc;
	struct fe_expr *expr;		/* IF, NUM_THREADS, FILTER, HINT, the chunk of SCHEDULE, COLLAPSE, ORDERED: typed; NULL when none */
	int value;			/* DEFAULT, PROC_BIND, SCHEDULE (kind), MEM_ORDER, ATOMIC_OP, REDUCTION (op), ATOMIC_DEFAULT_MEM_ORDER: the enum value */
	unsigned modifiers;		/* SCHEDULE: FE_OMP_SCHED_*; IF: 1 when "parallel:" was written; ORDER: 1 reproducible, 2 unconstrained; MEM_ORDER: 1 when implied by requires atomic_default_mem_order */
	struct fe_omp_item *items;	/* the list (arena), NULL when none */
	unsigned item_count;
	unsigned leaf;			/* after the split of a combined construct: 0 on both leaves, 1 on the outer leaf only, 2 on the inner leaf only */
};

/*
 * A set of symbols in first-insertion order (arena; grows by copying into
 * a larger arena array).  Zero-filled is the empty set.
 */
struct fe_omp_symbols {
	struct fe_symbol **symbols;
	unsigned count;
	unsigned capacity;
};

/*
 * The decision for one symbol on one leaf construct.
 */
struct fe_omp_binding {
	struct fe_symbol *original;
	struct fe_symbol *shadow;	/* NULL for SHARED and THREADPRIVATE */
	enum fe_omp_ds ds;
	int red_op;			/* REDUCTION: enum fe_omp_red_op */
	int implicit;			/* 1 when no clause named it */
};

/*
 * A canonical loop.  The expressions are the typed subtrees of the for
 * statement.  V, C, W and UW are the type names of the iteration count
 * rules: the loop variable's type, the type the test compares in, the
 * type of the count's rules and the unsigned type of V's width.
 *
 * Procedure referenced: [OMP52] 4.4.1 (canonical loop nest form, printed
 * pages 85 to 90) and 4.4.2 (the iteration count, printed page 91).
 */
struct fe_omp_loop {
	struct fe_stmt *for_stmt;
	struct fe_symbol *var;			/* the loop variable as the for statement names it (the shadow when there is one) */
	const struct fe_type *var_type;		/* V: the unqualified type of var */
	const struct fe_type *cmp_type;		/* C: the type the test compares in (the type of the test's operands after the usual arithmetic conversions) */
	const struct fe_type *count_type;	/* W: the integer type of the iteration count's rules */
	const struct fe_type *uw_type;		/* UW: the unsigned type of V's width (pointer var: of ptrdiff_t's width) */
	int is_pointer;
	uint64_t element_size;			/* pointer var: the size of the pointed-to type */
	enum fe_punct relop;			/* as written: FE_P_LT, LE, GT, GE, NE */
	int var_on_left;			/* the test is "var relop ub" */
	int increasing;				/* 1: var increases, 0: decreases */
	int step_negated;			/* the increment is "-= e" or "var = var - e" */
	int step_is_constant;
	int64_t step_constant;			/* the constant's value read in its type, when step_is_constant */
	struct fe_expr *lb;			/* the initial value, converted to V */
	struct fe_expr *ub;			/* the test's other operand, converted to C */
	struct fe_expr *step;			/* the increment's expression, NULL for ++ and -- */
	struct fe_omp_loop *inner;		/* collapse (not supported yet): the next loop of the nest, NULL for the innermost */
};

/*
 * The statement of an atomic construct as the checks read it (arena):
 * the forms of [OMP52] 4.3.1.3, so the translation does not read the
 * statement again.  For
 *   x binop= expr, x = x binop expr: binop, value_on_left 0;
 *   x = expr binop x: binop, value_on_left 1;
 *   x++, ++x: binop FE_P_PLUS, expr NULL (one); x--, --x: FE_P_MINUS, NULL;
 *   v = x (read): x, v; x = expr (write): x, expr;
 *   capture: the update as above and v, with capture_new 1 when v gets x
 *   after the update (v = ++x, v = x binop= expr, { x binop= expr; v = x; })
 *   and 0 before (v = x++, { v = x; x binop= expr; }).
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (atomic structured blocks).
 */
struct fe_omp_atomic {
	enum fe_omp_atomic_op op;	/* UPDATE, READ, WRITE or CAPTURE */
	int capture_new;		/* CAPTURE: 1 when v is x after the update */
	int value_on_left;		/* UPDATE, CAPTURE: the form x = expr binop x */
	enum fe_punct binop;		/* UPDATE, CAPTURE: FE_P_PLUS, MINUS, STAR, SLASH, AMP, CARET, PIPE, SHL or SHR */
	struct fe_expr *x;		/* the lvalue x (typed) */
	struct fe_expr *v;		/* READ, CAPTURE: the lvalue v; else NULL */
	struct fe_expr *expr;		/* WRITE, UPDATE, CAPTURE: the expression (typed, not yet converted); NULL for ++ and -- */
};

/*
 * One construct or directive (arena).
 */
struct fe_omp {
	enum fe_omp_kind kind;
	struct zc_loc loc;
	enum fe_omp_place place;
	int master_spelling;		/* "master" or "parallel master" was written (deprecated spellings of masked) */
	struct fe_omp_clause *clauses;	/* arena array in source order */
	unsigned clause_count;
	const char *critical_name;	/* CRITICAL: the interned name, NULL for unnamed */
	struct fe_stmt *stmt;		/* the FE_S_OMP statement of this construct */
	struct fe_stmt *body;		/* the associated statement (stmt->body is the same); NULL for a stand-alone directive; SECTIONS: the block of the section statements */
	struct fe_scope *scope;		/* the construct's scope while it is open; dangling after it closes */
	unsigned scope_depth;		/* scope->depth, kept after the scope closes */
	struct fe_omp *parent;		/* the enclosing open construct, NULL at the outermost */
	struct fe_omp *split_outer;	/* combined constructs after the split: the outer leaf (its body holds the inner leaf's FE_S_OMP) */
	struct fe_omp *split_inner;	/* combined constructs after the split: the inner leaf */
	struct fe_omp_symbols own;	/* the shadows the construct declared (clauses, loop variable, deferred) */
	struct fe_omp_symbols refs;	/* the automatic symbols outside the construct it refers to: names in its block, the data-sharing clauses but private and the clause expressions of inner constructs, and its own firstprivate, lastprivate and reduction originals */
	struct fe_omp_symbols implicit_firstprivate;	/* deferred shadows of default(firstprivate) */
	struct fe_omp_symbols none_reported;	/* default(none): the symbols already reported, so that a second reference does not repeat the error */
	struct fe_omp_binding *bindings;	/* one per symbol the leaf decides (arena) */
	unsigned binding_count;
	struct fe_omp_loop *loop;	/* FOR and PARALLEL_FOR (and its inner leaf after the split); NULL for the others and before the loop check */
	struct fe_omp_atomic *atomic;	/* ATOMIC: the statement's form, filled by the atomic checks; NULL for the others */
	unsigned collapse;		/* FOR and PARALLEL_FOR: the number of loops of the nest (1 without the collapse clause; more is not supported yet), 0 for the others */
};

/*
 * Tells whether the current token carries an OpenMP pragma not yet
 * claimed: 1 or 0.  Always 0 without openmp.
 */
int fe_omp_pending(struct fe_ctx *ctx);

/*
 * Processes the first unclaimed pragma of the current token at place:
 * claims it, reads the directive and its clauses from the pragma's tokens
 * and, for a construct with an associated statement, reads that statement
 * in the construct's scope and runs fe_omp_finish.
 *
 * Returns the FE_S_OMP statement, or NULL at file scope, for a declarative
 * directive and after an error in the directive (the associated statement
 * is then still read, as an ordinary statement of the caller's place, so
 * no token is lost).  A stand-alone directive never consumes an ordinary
 * token.  The untrusted tokens of the line are read within their array and
 * every nesting is bounded by the parser's own limits.
 *
 * Procedure referenced: [OMP52] 3.1 (directive format), 4.3 (structured
 * blocks), 17.3 (combined directive names).
 */
struct fe_stmt *fe_omp_parse_pragma(struct fe_ctx *ctx, enum fe_omp_place place);

/*
 * Processes the unclaimed pragmas of the EOF token by the rules of an
 * external declaration's place (each is diagnosed once).
 */
void fe_omp_eof_pragmas(struct fe_ctx *ctx);

/*
 * Appends the S-expression of omp (kind, place, clauses, name, body) to
 * out, for tests and -dump.
 */
void fe_omp_dump(const struct fe_omp *omp, struct zc_buf *out);

/*
 * Adds symbol to set unless it is there already (arena of ctx).
 */
void fe_omp_symbols_add(struct fe_ctx *ctx, struct fe_omp_symbols *set, struct fe_symbol *symbol);

/*
 * Tells whether set holds symbol: 1 or 0.
 */
int fe_omp_symbols_has(const struct fe_omp_symbols *set, const struct fe_symbol *symbol);

/*
 * Runs the passes over omp after its associated statement was read:
 * fe_omp_loop_check, fe_omp_split, fe_omp_sema, fe_omp_refs and
 * fe_omp_check, in that order; a pass that reports an error stops the
 * later ones for this construct (the parse goes on).
 */
void fe_omp_finish(struct fe_ctx *ctx, struct fe_omp *omp);

/*
 * Declares in omp's scope the shadows of the variables of its private,
 * firstprivate, lastprivate and reduction clauses (type of the original,
 * automatic storage) and, for a loop construct whose statement starts with
 * "for ( IDENT =" (looked at with fe_peek up to distance 3), the shadow of
 * the loop variable unless a clause already made one.  The shadows go
 * into omp->own and each item's shadow.  A threadprivate loop variable is
 * an error and gets no shadow.
 *
 * Procedure referenced: [OMP52] 5.1.1 (predetermined: the loop iteration
 * variable is private), 4.4.1 (the loop variable may not be
 * threadprivate).
 */
void fe_omp_declare_shadows(struct fe_ctx *ctx, struct fe_omp *omp);

/*
 * Binds a name that the front end has just looked up to symbol through
 * the constructs open around it: for each construct inside the scope that
 * declared symbol, from the outermost, a predetermined or clause-listed
 * binding is passed on, default(private) and default(firstprivate) declare
 * a deferred shadow in that construct's scope, and default(none) is an
 * error (once per symbol and construct).  Returns the innermost binding;
 * symbol itself without openmp or without an open construct.
 *
 * Procedure referenced: [OMP52] 5.1.1 (implicitly determined attributes)
 * and 5.4.1 (default).
 */
struct fe_symbol *fe_omp_bind_implicit(struct fe_ctx *ctx, struct fe_symbol *symbol, const struct zc_loc *loc);

/*
 * Reads the loops of collapse(n) after the first one (not supported yet:
 * called from the loop body hook only while levels remain): a '{' may
 * enclose the inner loop, which is read with fe_parse_statement after the
 * shadow of its variable.  Returns the inner for statement.
 *
 * Procedure referenced: [OMP52] 4.4.1 (loop-body of the canonical loop
 * nest form, printed page 86).
 */
struct fe_stmt *fe_omp_collapse_body(struct fe_ctx *ctx);

/*
 * Looks name up in the ordinary name space, innermost scope first, as
 * fe_scope_lookup does, and also gives the scope that declared it through
 * *scope (not written when nothing is found).  Returns the symbol or NULL.
 */
struct fe_symbol *fe_scope_lookup_scope(struct fe_ctx *ctx, const char *name, struct fe_scope **scope);

/*
 * Splits a combined construct (parallel for, parallel sections, parallel
 * masked) into an outer parallel leaf and an inner leaf, giving each
 * clause to its leaf and adding shared on the outer leaf for the
 * firstprivate, lastprivate and reduction variables of a parallel for and
 * parallel sections; nowait on a combined construct is an error.  Every
 * later pass sees the leaves only.  0, or -1 after an error.
 *
 * Procedure referenced: [OMP52] 17.2 (clauses on combined constructs),
 * 17.4 (no nowait on a combined parallel construct).
 */
int fe_omp_split(struct fe_ctx *ctx, struct fe_omp *omp);

/*
 * Decides the data-sharing attribute of each symbol on each leaf
 * (bindings) and checks the clause restrictions: duplicates (on the
 * directive as written), threadprivate, the loop variable, const,
 * incomplete and variably modified types, the reduction identifier and
 * type, and the worksharing clauses against the enclosing parallel.  0, or
 * -1 after an error.
 *
 * Procedure referenced: [OMP52] 5.1 (data-sharing rules), 5.3, 5.4
 * (clauses), 5.5.5 and 5.5.8 (reduction).
 */
int fe_omp_sema(struct fe_ctx *ctx, struct fe_omp *omp);

/*
 * Checks that the statement of a loop construct is a canonical loop and
 * fills omp->loop.  0, or -1 after an error.
 *
 * Procedure referenced: [OMP52] 4.4.1 (canonical loop nest form).
 */
int fe_omp_loop_check(struct fe_ctx *ctx, struct fe_omp *omp);

/*
 * Builds the typed expression of the iteration count of loop (I64 when
 * the front end translates it, unsigned) from the values lbv, ubv and
 * stv of the bound, the test's other operand and the increment: zero when
 * the first test fails in C, else the distance and step in UW and the
 * division by "s | (s == 0)".  The expressions are not evaluated more
 * than once in the result.
 *
 * Procedure referenced: [OMP52] 4.4.2 (printed page 91, lines 1 to 16).
 */
struct fe_expr *fe_omp_loop_count(struct fe_ctx *ctx, const struct fe_omp_loop *loop, struct fe_expr *lbv, struct fe_expr *ubv, struct fe_expr *stv);

/*
 * Builds the typed expression of the loop variable's value at logical
 * iteration index: lbv plus (or minus) index times the step, computed in
 * UW and converted to V (pointer arithmetic for a pointer variable).
 *
 * Procedure referenced: [OMP52] 4.4.2.
 */
struct fe_expr *fe_omp_loop_value(struct fe_ctx *ctx, const struct fe_omp_loop *loop, struct fe_expr *lbv, struct fe_expr *stv, struct fe_expr *index);

/*
 * Fills omp->refs: the automatic symbols outside the construct that it
 * refers to by name in its structured block, through the data-sharing
 * clauses (but private) and the clause expressions of inner constructs,
 * and its own firstprivate, lastprivate and reduction originals.
 * Computed per leaf after the split.  0, or -1 after an error.
 *
 * Procedure referenced: [OMP52] 5.1.1 (implicit references), 10.1.1 and
 * 11.5.3 (clause expressions refer to the enclosing constructs' variables).
 */
int fe_omp_refs(struct fe_ctx *ctx, struct fe_omp *omp);

/*
 * Checks the placement of omp and its structured block: stand-alone
 * directives as substatements or after labels, closely nested regions,
 * critical with the same name, branches into and out of the block,
 * va_start in a parallel region, order(concurrent), and the form and
 * memory order of atomic.  0, or -1 after an error.
 *
 * Procedure referenced: [OMP52] 3.1, 4.3, 4.3.1.3 (atomic structured
 * blocks), 10.3 (order), 15.8.4 (atomic restrictions), 17.1 (nesting).
 */
int fe_omp_check(struct fe_ctx *ctx, struct fe_omp *omp);

/*
 * Checks the branches of a whole function body against the structured
 * blocks of its constructs (goto by label, after every label is known).
 *
 * Procedure referenced: [OMP52] 4.3 (no branch into or out of a
 * structured block).
 */
void fe_omp_check_function(struct fe_ctx *ctx, struct fe_function *function);

/*
 * Generates the IR of an FE_S_OMP statement (called from fe_irgen_stmt):
 * 0, or -1 after a diagnostic ("OpenMP constructs are not supported yet"
 * for a construct the translation does not make yet).  For a parallel
 * construct, in the enclosing function: the slots of refs minus own, the
 * clause expressions, the firstprivate values, om_region_begin, the slots
 * of own (with their initial values), the structured block, the reduction
 * combine and om_region_end.  Worksharing constructs are made in place
 * with the om_* builders.
 *
 * Procedure referenced: [OMP52] 10.1, 11.1, 11.3, 11.5, 10.5, 15.2,
 * 15.3.1, 15.8.4, 15.8.5, 5.4 and 5.5.8.
 */
int fe_omp_irgen(struct fe_irgen *gen, const struct fe_stmt *stmt);

/*
 * Returns the frame slot of a local object, making it at the first call
 * (the slot of the irgen of declarations).  Defined in fe_irgen.c.
 */
uint32_t fe_irgen_local_slot(struct fe_irgen *gen, struct fe_symbol *symbol);

/*
 * Returns a new frame slot for a temporary of size and align (a power of
 * two), never shared with another temporary.  Defined in fe_irgen.c.
 */
uint32_t fe_irgen_temporary_slot(struct fe_irgen *gen, uint64_t size, unsigned align);

#endif
