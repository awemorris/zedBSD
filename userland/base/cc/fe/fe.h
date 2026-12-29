/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The C front end: tokens, types, scopes, the syntax tree, semantic
 * checks, constant expressions, initializers and the translation to IR.
 *
 * A translation unit is parsed declaration by declaration; every full
 * expression is typed as soon as it is parsed (fe_sema_full_expr), and
 * function bodies are kept as trees until the end of the unit, when IR is
 * generated for the functions that are referenced or have external
 * linkage.  The language is C90 with the extensions zedBSD's headers need,
 * accepted silently in system headers, and the C99, C11, C17 and C23
 * editions selected by fe_options.standard.  Everything except fe_options_init and
 * fe_translate is internal to the front end and its tests.
 */

#ifndef ZCC_FE_FE_H
#define ZCC_FE_FE_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"

struct fe_asm;
struct fe_attrs;
struct fe_ctx;
struct fe_expr;
struct fe_function;
struct fe_init;
struct fe_irgen;
struct fe_omp;
struct fe_omp_gen;
struct fe_record;
struct fe_stmt;
struct fe_type;
struct fe_value;

/*
 * The E1 extensions, by bit number, for fe_extension: each is diagnosed at
 * most once per kind under -pedantic, and never for a token from a system
 * header.
 */
#define FE_EXT_LONG_LONG		0U
#define FE_EXT_RESTRICT			1U
#define FE_EXT_INLINE			2U
#define FE_EXT_STATIC_ASSERT		3U
#define FE_EXT_ATTRIBUTE		4U
#define FE_EXT_BUILTIN			5U
#define FE_EXT_BOOL			6U
#define FE_EXT_NONCONST_AGG_INIT	7U
#define FE_EXT_EXTENSION		8U
#define FE_EXT_EMPTY_TU			9U
#define FE_EXT_ANON_MEMBER		10U
#define FE_EXT_FLEXIBLE_MEMBER		11U
#define FE_EXT_ENUM_COMMA		12U
#define FE_EXT_BITFIELD_TYPE		13U
#define FE_EXT_BINARY_CONSTANT		14U	/* 0b and 0B integer constants: standard from C23 */
#define FE_EXT_TYPEOF			15U	/* __typeof__ and __typeof_unqual__: standard (as typeof) from C23 */
#define FE_EXT_STATIC_ASSERT_MESSAGE	16U	/* a static assertion without a message: standard from C23 */
#define FE_EXT_IMAGINARY_CONSTANT	17U	/* a floating constant with the suffix i or j (GNU): never standard */
#define FE_EXT_INT128			18U	/* __int128 (GNU): never standard */
#define FE_EXT_LABEL_DECLARATION	19U	/* a declaration right after a label: standard from C23 */
#define FE_EXT_LABEL_AT_END		20U	/* a label right before the closing brace of a block: standard from C23 */
#define FE_EXT_ATTRIBUTE_SPECIFIER	21U	/* a [[ ]] attribute specifier: standard from C23 */
#define FE_EXT_CONJUGATE		22U	/* ~ of a complex number, its conjugate (GNU): never standard */
#define FE_EXT_CASE_RANGE		23U	/* case LOW ... HIGH (GNU): never standard */
#define FE_EXT_ENUM_UNDERLYING		24U	/* an enum type specifier, enum E : type: standard from C23 */

/*
 * The deepest nesting the front end reads and checks by recursion: the
 * statements, expressions, declarators and type specifiers open at once in
 * the parser, and the height of an expression tree with the levels open
 * around it in the semantic pass; also the deepest chain of derivations and
 * members of a type.  1024 levels of the costliest kind take less than 5 MiB
 * of the 8 MiB main stack.
 */
#define FE_NESTING_MAX		1024U

/*
 * The deepest recursion of the IR generator (expressions and statements).
 */
#define FE_IRGEN_DEPTH_MAX	2048U


/*
 * The language the source is read as (-std=).
 *
 * The values are in the order of the editions, so a rule that holds from one
 * edition on is written as standard >= FE_STD_Cnn.  C11 is read by the rules
 * of C17, which only corrected it; the two differ in the name the
 * diagnostics give the edition.
 *
 * Values referenced: [C23] Annex M.4 and [C17] Annex M.3 (the editions).
 */
enum fe_standard {
	FE_STD_C89,		/* ISO C90 with the E1 extensions */
	FE_STD_C99,		/* ISO/IEC 9899:1999 */
	FE_STD_C11,		/* ISO/IEC 9899:2011, read by the rules of C17 */
	FE_STD_C17,		/* ISO/IEC 9899:2018 */
	FE_STD_C23		/* ISO/IEC 9899:2024 */
};

/*
 * What a translation is told: the standard, the extension diagnostics, and the
 * switches the tests use.
 */
struct fe_options {
	enum fe_standard standard;	/* FE_STD_C89 for cc and c89 */
	int pedantic;		/* -pedantic: every extension of the selected standard warns once per kind */
	int pedantic_errors;	/* -pedantic-errors: every E1 extension is an error */
	int allow_bool;		/* accept _Bool in C89 (an E1 extension); 1 by default */
	int warn_all;		/* -Wall: implicit int, implicit function declaration, unused, etc. */
	int gnu_dialect;	/* the GNU dialect of the standard (cc without an ISO name of -std= and without -ansi): in C89 a call of alloca without a declaration is the builtin; 0 by default */
	int syntax_only;	/* tests: parse and scope only (no sema, no constants, no IR) */
	int no_codegen;		/* tests: parse, sema, constants and initializers, but no IR */
	void (*test_hook)(void *argument, const struct fe_expr *expr);	/* tests: called with every typed full expression */
	void *test_hook_argument;
	int openmp;		/* -fopenmp: OpenMP directives are parsed, checked and translated (fe_omp.h); 0 by default, when a "#pragma omp" line never reaches the front end */
	int header;		/* the unit is a header (-x c-header): its unused static names are not warned about */
	int freestanding;	/* -ffreestanding: a freestanding environment, where main is an ordinary function (C17 5.1.2.1); 0 by default, a hosted one */
	unsigned default_visibility;	/* -fvisibility=: the ZC_STV_* of every definition with external linkage that names no visibility; ZC_STV_DEFAULT by default */
	int no_warn_pragmas;	/* -Wno-pragmas: suppress #pragma pack warnings; 0 by default */
};


/*
 * Sets the default options: C89 with the E1 extensions accepted silently, _Bool accepted, no -Wall, everything else 0.
 */
void fe_options_init(struct fe_options *options);

/*
 * Translates one translation unit from pp into module.
 *
 * Pulls every token of pp, adds the functions and objects to module and
 * checks the result with ir_verify.  Every standard of enum fe_standard is
 * read; the driver refuses a standard that is not supported yet before it
 * calls this function.  Returns 0, or -1 when errors were reported.
 */
int fe_translate(const struct fe_options *options, struct pp_state *pp, struct ir_module *module, struct zc_diag *diag);

/*
 * The kinds of tokens the parser sees.
 */
enum fe_token_kind {
	FE_T_EOF,
	FE_T_IDENT,		/* identifier that is not a keyword */
	FE_T_KEYWORD,
	FE_T_INT_CONST,
	FE_T_FLOAT_CONST,
	FE_T_CHAR_CONST,	/* integer character constant, or wide L'x' */
	FE_T_STRING,		/* after adjacent-literal concatenation */
	FE_T_PUNCT
};

/*
 * Keywords of C90 6.1.1, then the reserved-name keywords of the extensions,
 * then the C99 and C11 keywords, then the C23 keywords that have no older
 * spelling.  The C23 spellings bool, alignas, alignof, static_assert and
 * thread_local are the keywords _Bool, _Alignas, _Alignof, _Static_assert
 * and _Thread_local (C23 6.4.1p3).
 */
enum fe_keyword {
	FE_KW_NONE,
	FE_KW_AUTO, FE_KW_BREAK, FE_KW_CASE, FE_KW_CHAR, FE_KW_CONST, FE_KW_CONTINUE,
	FE_KW_DEFAULT, FE_KW_DO, FE_KW_DOUBLE, FE_KW_ELSE, FE_KW_ENUM, FE_KW_EXTERN,
	FE_KW_FLOAT, FE_KW_FOR, FE_KW_GOTO, FE_KW_IF, FE_KW_INT, FE_KW_LONG,
	FE_KW_REGISTER, FE_KW_RETURN, FE_KW_SHORT, FE_KW_SIGNED, FE_KW_SIZEOF,
	FE_KW_STATIC, FE_KW_STRUCT, FE_KW_SWITCH, FE_KW_TYPEDEF, FE_KW_UNION,
	FE_KW_UNSIGNED, FE_KW_VOID, FE_KW_VOLATILE, FE_KW_WHILE,
	/* E1 */
	FE_KW_RESTRICT,		/* __restrict, __restrict__ */
	FE_KW_INLINE,		/* __inline, __inline__, and inline when not strict */
	FE_KW_STATIC_ASSERT,	/* _Static_assert */
	FE_KW_ATTRIBUTE,	/* __attribute__, __attribute */
	FE_KW_EXTENSION,	/* __extension__ */
	FE_KW_BOOL,		/* _Bool: C89 only when options->allow_bool; always in C99/C17 */
	FE_KW_SIGNED_ALT,	/* __signed, __signed__ (same as signed) */
	FE_KW_CONST_ALT,	/* __const, __const__ */
	FE_KW_VOLATILE_ALT,	/* __volatile, __volatile__ */
	FE_KW_VA_LIST,		/* __builtin_va_list */
	FE_KW_VA_START, FE_KW_VA_ARG, FE_KW_VA_END, FE_KW_VA_COPY,
	FE_KW_OFFSETOF,		/* __builtin_offsetof */
	FE_KW_TYPES_COMPATIBLE_P,	/* __builtin_types_compatible_p(type, type): the int constant 1 or 0 */
	FE_KW_ASM,		/* __asm__, __asm: file-scope asm and the asm label of a declaration (the plain spelling asm stays an identifier, because the front end has no GNU dialect) */
	/* C99 and C11 keywords: recognized only when options->standard selects them */
	FE_KW_COMPLEX,		/* _Complex (C99) */
	FE_KW_ALIGNAS,		/* _Alignas (C11) */
	FE_KW_ALIGNOF,		/* _Alignof (C11) */
	FE_KW_ATOMIC,		/* _Atomic (C11) */
	FE_KW_GENERIC,		/* _Generic (C11) */
	FE_KW_NORETURN,		/* _Noreturn (C11) */
	FE_KW_THREAD_LOCAL,	/* _Thread_local (C11) */
	/* C23 keywords (C23 6.4.1): recognized only in C23, except the reserved spellings __typeof__, __typeof, __typeof_unqual__ and __typeof_unqual, which every standard reads */
	FE_KW_TYPEOF,		/* typeof (C23 6.7.3.6) */
	FE_KW_TYPEOF_UNQUAL,	/* typeof_unqual (C23 6.7.3.6) */
	FE_KW_CONSTEXPR,	/* constexpr (C23 6.7.2) */
	FE_KW_NULLPTR,		/* nullptr (C23 6.4.4.6) */
	FE_KW_TRUE,		/* true (C23 6.4.4.6) */
	FE_KW_FALSE,		/* false (C23 6.4.4.6) */
	FE_KW_BITINT,		/* _BitInt (C23 6.7.3.1) */
	FE_KW_DECIMAL32,	/* _Decimal32: read only to diagnose it (decimal floating types are not supported) */
	FE_KW_DECIMAL64,	/* _Decimal64: as _Decimal32 */
	FE_KW_DECIMAL128,	/* _Decimal128: as _Decimal32 */
	FE_KW_REAL,		/* __real__, __real (GNU) */
	FE_KW_IMAG,		/* __imag__, __imag (GNU) */
	/* GNU */
	FE_KW_LABEL,		/* __label__: a local label declaration at the start of a block */
	FE_KW_INT128,		/* __int128 */
	FE_KW_AUTO_TYPE,	/* __auto_type */
	FE_KW_COUNT
};

/*
 * Punctuators of C90 6.1.5 and 6.1.6 that reach the parser.
 */
enum fe_punct {
	FE_P_NONE,
	FE_P_LBRACKET, FE_P_RBRACKET, FE_P_LPAREN, FE_P_RPAREN, FE_P_LBRACE, FE_P_RBRACE,
	FE_P_DOT, FE_P_ARROW, FE_P_INC, FE_P_DEC, FE_P_AMP, FE_P_STAR, FE_P_PLUS,
	FE_P_MINUS, FE_P_TILDE, FE_P_BANG, FE_P_SLASH, FE_P_PERCENT, FE_P_SHL, FE_P_SHR,
	FE_P_LT, FE_P_GT, FE_P_LE, FE_P_GE, FE_P_EQ, FE_P_NE, FE_P_CARET, FE_P_PIPE,
	FE_P_ANDAND, FE_P_OROR, FE_P_QUESTION, FE_P_COLON, FE_P_ASSIGN,
	FE_P_MUL_ASSIGN, FE_P_DIV_ASSIGN, FE_P_MOD_ASSIGN, FE_P_ADD_ASSIGN,
	FE_P_SUB_ASSIGN, FE_P_SHL_ASSIGN, FE_P_SHR_ASSIGN, FE_P_AND_ASSIGN,
	FE_P_XOR_ASSIGN, FE_P_OR_ASSIGN, FE_P_COMMA, FE_P_SEMICOLON, FE_P_ELLIPSIS,
	FE_P_COLONCOLON		/* :: (C23 6.4.6), in attribute prefixes only; two FE_P_COLON before C23 */
};

/*
 * Which type an integer constant received by the list of C90 6.1.3.2, or by
 * the C23 rules for bit-precise constants (C23 6.4.4.2p6) and for the
 * predefined constants true and false (C23 6.4.4.6p3).
 */
enum fe_int_const_type {
	FE_ICT_INT, FE_ICT_UINT, FE_ICT_LONG, FE_ICT_ULONG, FE_ICT_LLONG, FE_ICT_ULLONG,
	FE_ICT_BITINT,		/* wb suffix: _BitInt(N), N in fe_token.bit_width or fe_expr.int_bit_width */
	FE_ICT_UBITINT,		/* wb suffix with u: unsigned _BitInt(N), N as for FE_ICT_BITINT */
	FE_ICT_BOOL		/* true or false: type bool, value 1 or 0 */
};

/*
 * Which type a floating constant received by its suffix.
 */
enum fe_float_const_type {
	FE_FCT_FLOAT, FE_FCT_DOUBLE, FE_FCT_LONG_DOUBLE
};

/*
 * The prefix of a character constant or string literal.
 */
enum fe_char_kind {
	FE_CHAR_PLAIN,		/* '' "" */
	FE_CHAR_WIDE,		/* L */
	FE_CHAR_UTF8,		/* u8 (C11 strings) */
	FE_CHAR_UTF16,		/* u (C11) */
	FE_CHAR_UTF32		/* U (C11) */
};

/*
 * The kinds of pragma lines the front end receives from the preprocessor.
 */
enum fe_pragma_kind {
	FE_PRAGMA_OMP,		/* #pragma omp and _Pragma("omp ..."), with fe_options.openmp */
	FE_PRAGMA_LOOP,		/* ivdep, vector, novector, simd, GCC ivdep|unroll|novector, with pp_options.loop_pragmas */
	FE_PRAGMA_OPTIONS	/* GCC target|push_options|pop_options|reset_options|visibility */
};

/*
 * One pragma line between PP_TOKEN_PRAGMA_BEGIN and PP_TOKEN_PRAGMA_END,
 * attached to the next ordinary token (EOF included) by the token source
 * (arena, lives as long as the translation).
 *
 * The entries of statements, block items and external declarations
 * process the first pragma of the current token that is not claimed yet;
 * fe_advance diagnoses a pragma still unclaimed when its token is consumed
 * (an OpenMP directive is an error, a loop pragma a warning), so every
 * pragma is diagnosed at most once.  An options pragma may stand before any
 * token: fe_advance claims it and puts it in fe_lexer.options_first, where it
 * waits for the next declaration of a function or of a name with external
 * linkage.  Lookahead counts ordinary tokens
 * only, so how far the parser has peeked does not change where a pragma
 * is attached.
 */
struct fe_pragma {
	enum fe_pragma_kind kind;
	const char *name;		/* the BEGIN spelling (interned): "omp", "ivdep", ... */
	struct zc_loc loc;		/* the BEGIN */
	struct zc_loc end_loc;		/* the END */
	const struct pp_token *tokens;	/* the tokens between BEGIN and END, copied (arena); NULL when none */
	unsigned token_count;
	int claimed;			/* processed by an entry, or diagnosed; set only through fe_pragma_claim and fe_skip_token */
	struct fe_pragma *next;		/* the next pragma attached to the same token, in source order; NULL at the last */
	struct fe_pragma *next_options;	/* OPTIONS: the next one in fe_lexer.options_first; NULL at the last */
};

/*
 * One token as the parser sees it.
 */
struct fe_token {
	enum fe_token_kind kind;
	struct zc_loc loc;
	const char *spelling;		/* interned (cpp's table); for STRING the first literal's spelling */
	size_t length;
	enum fe_keyword keyword;	/* FE_T_KEYWORD */
	enum fe_punct punct;		/* FE_T_PUNCT */
	uint64_t int_value;		/* FE_T_INT_CONST (bits), FE_T_CHAR_CONST (value as int, sign-extended) */
	enum fe_int_const_type int_type;	/* FE_T_INT_CONST; FE_ICT_INT for a narrow char constant */
	unsigned bit_width;		/* FE_T_INT_CONST of FE_ICT_BITINT or FE_ICT_UBITINT: the N of its _BitInt(N) type, 1 to FE_BITINT_MAXWIDTH; 0 otherwise */
	int wide;			/* FE_T_CHAR_CONST, FE_T_STRING: L prefix */
	enum fe_char_kind char_kind;	/* FE_T_CHAR_CONST, FE_T_STRING: prefix (u, U, u8 are C11) */
	int hex_float;			/* FE_T_FLOAT_CONST written in hexadecimal (C99) */
	int imaginary;			/* FE_T_FLOAT_CONST with the suffix i, I, j or J (GNU): the value is the imaginary part */
	struct zc_fp float_value;	/* FE_T_FLOAT_CONST, rounded to its type's format */
	enum fe_float_const_type float_type;
	const unsigned char *bytes;	/* FE_T_STRING: element values in target order, with the terminating zero; arena */
	size_t element_count;		/* FE_T_STRING: elements including the terminating zero */
	unsigned element_size;		/* FE_T_STRING: 1, or the wchar_t size */
	int from_system_header;		/* the pp token carried PP_TOKEN_SYSTEM_HEADER */
	int preceded_by_space;		/* white space, a comment or the start of a line came before the pp token (PP_TOKEN_LEADING_SPACE or PP_TOKEN_LINE_START) */
	struct fe_pragma *pragmas;	/* the pragma lines met just before this token, in source order; NULL for none */
};

/*
 * The token source with lookahead, owned by struct fe_ctx.
 */
struct fe_lexer {
	struct pp_state *pp;
	struct zc_arena *arena;		/* string bytes */
	struct zc_diag *diag;
	const struct zc_target *target;
	const struct fe_options *options;
	struct fe_token ahead[4];	/* ring of lookahead tokens */
	unsigned ahead_start;
	unsigned ahead_count;
	struct pp_token pending;	/* a pp token read past a string literal run */
	int has_pending;
	int at_end;
	const char *kw_spelling[FE_KW_COUNT * 2];	/* interned keyword spellings (two per keyword at most) */
	enum fe_keyword kw_value[FE_KW_COUNT * 2];
	unsigned kw_count;
	const struct pp_token *array;	/* while array_active: the pp tokens read in place of pp_next (a pragma's tokens) */
	unsigned array_count;
	unsigned array_next;		/* the index of the next array token to read */
	struct zc_loc array_end_loc;	/* the place of the FE_T_EOF read after the array */
	int array_active;		/* 1 between fe_lexer_push_array and fe_lexer_pop (an array of 0 tokens is still active) */
	unsigned long pragmas_claimed;	/* how many pragmas were claimed so far: a loop that recovers from an error tells progress by it */
	struct fe_pragma *options_first;	/* the options pragmas passed and not yet carried out, in source order; NULL for none */
	struct fe_pragma *options_last;	/* the last of them; meaningless when options_first is NULL */
};

/*
 * The state of a token source that fe_lexer_push_array saves and
 * fe_lexer_pop puts back: the lookahead ring and the pp token read past a
 * string literal run.
 */
struct fe_lexer_saved {
	struct fe_token ahead[4];	/* the same size as struct fe_lexer's ahead (keep the two equal) */
	unsigned ahead_start;
	unsigned ahead_count;
	struct pp_token pending;
	int has_pending;
	int at_end;
};


/*
 * Initializes a token source over pp and interns the keyword spellings of the selected standard in the preprocessor's table.
 */
void fe_lexer_init(struct fe_lexer *lexer, struct pp_state *pp, struct zc_arena *arena, const struct zc_target *target, const struct fe_options *options, struct zc_diag *diag);

/*
 * Distance 0..3.
 */
const struct fe_token *fe_peek(struct fe_lexer *lexer, unsigned distance);

/*
 * Consumes the current token.
 */
void fe_advance(struct fe_lexer *lexer);

/*
 * Claims the options pragmas of the current token and puts them in options_first.
 *
 * fe_advance does this for the token it consumes; the end of the input is
 * not consumed, and its reader calls it.
 */
void fe_lexer_take_options(struct fe_lexer *lexer);

/*
 * Makes the token source read count pp tokens (a pragma line's tokens)
 * in place of the preprocessor, and then FE_T_EOF at end_loc for every
 * further read, until fe_lexer_pop.
 *
 * The lookahead ring, the pending pp token, has_pending and at_end are
 * first saved into *saved, then the ring is emptied and has_pending and
 * at_end are set to 0.  Only the call of pp_next is replaced: a pp token
 * pending after a string literal run is still read first, and keywords,
 * numbers, characters and string literals (with their concatenation) are
 * converted as from the preprocessor.  tokens may be NULL when count is
 * 0.  tokens, end_loc and saved must outlive the push.  Pushing while an
 * array is active is an internal error (directives do not nest).
 *
 * Procedure referenced: [OMP52] 3.1 (the directive-specification is a
 * sequence of preprocessing tokens; clause arguments are C expressions).
 */
void fe_lexer_push_array(struct fe_lexer *lexer, const struct pp_token *tokens, unsigned count, const struct zc_loc *end_loc, struct fe_lexer_saved *saved);

/*
 * Ends the array of fe_lexer_push_array: the rest of the array and any
 * token read from it into the ring or into pending are dropped, and the
 * ring, pending, has_pending and at_end are put back from *saved, so the
 * tokens peeked before the push (up to 4) are read again as they were.
 * Popping with no array active is an internal error.
 */
void fe_lexer_pop(struct fe_lexer *lexer, const struct fe_lexer_saved *saved);

/*
 * Consumes the current token as error recovery does: every pragma of the
 * token not yet claimed is claimed silently (fe_pragma_claim), then the
 * token is consumed with fe_advance, which then has nothing to diagnose.
 */
void fe_skip_token(struct fe_lexer *lexer);

/*
 * Marks pragma as processed: claimed becomes 1 and pragmas_claimed grows
 * by 1.  Claiming a pragma twice is an internal error.  Every claim goes
 * through here, so pragmas_claimed counts the progress of the entries.
 */
void fe_pragma_claim(struct fe_lexer *lexer, struct fe_pragma *pragma);

/*
 * Consumes and returns 1 when it matches.
 */
int fe_accept_punct(struct fe_lexer *lexer, enum fe_punct punct);

/*
 * Diagnoses when missing; 1/0.
 */
int fe_expect_punct(struct fe_lexer *lexer, enum fe_punct punct, const char *context);

/*
 * Consumes the current token when it is keyword: 1, else 0.
 */
int fe_accept_keyword(struct fe_lexer *lexer, enum fe_keyword keyword);

/*
 * Converts a pp-number to an integer or floating constant token (C90 6.1.3.1, 6.1.3.2): 1, or 0 after a diagnostic.
 */
int fe_convert_pp_number(struct fe_lexer *lexer, const struct pp_token *pp_token, struct fe_token *token);

/*
 * Converts a character constant to its value (C90 6.1.3.4): 1, or 0 after a diagnostic.
 */
int fe_convert_char_constant(struct fe_lexer *lexer, const struct pp_token *pp_token, struct fe_token *token);

/*
 * Concatenates adjacent string literals into one token with its element bytes in target order (C90 6.1.4): 1, or 0 after a diagnostic.
 */
int fe_convert_string(struct fe_lexer *lexer, const struct pp_token *literals, unsigned literal_count, struct fe_token *token);

/*
 * The kinds of C types.
 */
enum fe_type_kind {
	FE_TY_VOID,
	FE_TY_BOOL,		/* E1 _Bool */
	FE_TY_CHAR, FE_TY_SCHAR, FE_TY_UCHAR,
	FE_TY_SHORT, FE_TY_USHORT, FE_TY_INT, FE_TY_UINT,
	FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG,
	FE_TY_FLOAT, FE_TY_DOUBLE, FE_TY_LDOUBLE,
	FE_TY_ENUM,
	FE_TY_POINTER, FE_TY_ARRAY, FE_TY_FUNCTION,
	FE_TY_STRUCT, FE_TY_UNION,
	FE_TY_COMPLEX_FLOAT, FE_TY_COMPLEX_DOUBLE, FE_TY_COMPLEX_LDOUBLE,	/* C99 _Complex */
	FE_TY_BITINT,		/* C23 _BitInt(N): one type per N in fe_type.bit_width, made by fe_type_bitint (not a basic type) */
	FE_TY_UBITINT,		/* C23 unsigned _BitInt(N): as FE_TY_BITINT */
	FE_TY_NULLPTR,		/* C23 nullptr_t (6.2.5p26, 7.21.2): a basic type, the size and alignment of char * */
	FE_TY_INT128, FE_TY_UINT128,	/* GNU __int128 and unsigned __int128: basic integer types of 16 bytes, on the targets that have them */
	FE_TY_COUNT
};

/*
 * The largest N of _BitInt(N) and unsigned _BitInt(N): the width of
 * unsigned long long, the least BITINT_MAXWIDTH the standard allows.  A
 * bit-precise type lives in the smallest integer container of 1, 2, 4 or 8
 * bytes, so the IR's integer types hold every one of them.
 *
 * Values referenced: [C23] 5.2.5.3.2 (BITINT_MAXWIDTH, at least
 * ULLONG_WIDTH), 6.7.3.1p4 (N up to BITINT_MAXWIDTH).
 */
#define FE_BITINT_MAXWIDTH	64U

#define FE_QUAL_CONST		1U
#define FE_QUAL_VOLATILE	2U
#define FE_QUAL_RESTRICT	4U	/* E1 in C89, a qualifier in C99: no code generation meaning */
#define FE_QUAL_ATOMIC		8U	/* C11 _Atomic qualifier (and _Atomic(type)) */


/*
 * The calling conventions a function type can name by an attribute.
 *
 * FE_CC_NONE is no attribute: the convention of the target.  On x86_64 the
 * convention of a function is the Microsoft one when FE_CC_MS is named, and
 * the System V one otherwise (FE_CC_SYSV only records that it was written).
 * FE_CC_REGPARM1 to FE_CC_REGPARM3 are the i386 regparm(n): the first n
 * integer arguments travel in eax, edx and ecx.
 */
#define FE_CC_NONE	0U
#define FE_CC_MS	1U
#define FE_CC_SYSV	2U
#define FE_CC_REGPARM1	3U
#define FE_CC_REGPARM2	4U
#define FE_CC_REGPARM3	5U

/* Tells whether a function's parameter part names the Microsoft x64 convention (NULL names none). */
#define FE_FUNC_IS_MS(info)	((info) != NULL && (info)->call_conv == FE_CC_MS)

/* The number of arguments a function's parameter part passes in registers by regparm: 0 to 3 (NULL names none). */
#define FE_FUNC_REGPARM(info)	((info) != NULL && (info)->call_conv >= FE_CC_REGPARM1 && (info)->call_conv <= FE_CC_REGPARM3 ? (info)->call_conv - FE_CC_REGPARM1 + 1U : 0U)

/*
 * One parameter of a function type.
 */
struct fe_param {
	const char *name;		/* interned; NULL in an abstract declarator */
	const struct fe_type *type;	/* after the array/function adjustment of 6.7.1 */
	struct zc_loc loc;
	unsigned storage_register;	/* declared register */
};

/*
 * The parameter part of a function type.
 */
struct fe_func_info {
	unsigned call_conv;		/* FE_CC_*: the calling convention an attribute named; FE_CC_NONE when none */
	int prototyped;			/* has a parameter type list (6.5.4.3) */
	int variadic;			/* ends in ", ..." */
	unsigned param_count;
	const struct fe_param *params;	/* arena */
	int old_style;			/* identifier-list definition: params hold the promoted types */
};

/*
 * A C type.  Types are built once and shared; a qualified version is a separate node
 * whose `unqualified` points to the plain one.  Types live in the translation unit's arena.
 */
/*
 * A C type. Types are built once and shared; a qualified version is a separate
 * node whose unqualified field points to the plain one. Types live in the
 * translation unit's arena.
 */
struct fe_type {
	enum fe_type_kind kind;
	unsigned quals;			/* FE_QUAL_* */
	const struct fe_type *unqualified;	/* this node when quals == 0 */
	const struct fe_type *base;	/* POINTER: pointee; ARRAY: element; FUNCTION: return type */
	uint64_t array_length;		/* ARRAY */
	int array_complete;		/* ARRAY: length known (a VLA is complete with is_vla set) */
	int is_vla;			/* ARRAY: C99 variable length array */
	struct fe_expr *vla_length;	/* ARRAY with is_vla: the size expression ([*] in a prototype: NULL) */
	uint32_t vla_size_vreg;		/* ARRAY with is_vla: IR register holding the whole array's byte size, plus 1; 0 until irgen evaluates the size at the declaration (irgen writes it through a cast: the node is the function's own) */
	const struct fe_symbol *vla_owner;	/* ARRAY with is_vla: the declaration (typedef, object or parameter) that evaluates the node; every other declaration, typeof and type name only reads the register it filled.  NULL for a type name inside an expression (a cast) and for a declaration specifier's type name no declarator has claimed yet: evaluated where it is reached; set by declare */
	int vla_borrowed;		/* ARRAY with is_vla: a node with no owner that typeof (expression) or auto took as the type of an expression; a declaration does not claim it */
	const struct fe_type *vla_origin;	/* ARRAY with is_vla: for a node made as a copy of another (a qualified copy, or the array typeof_unqual rebuilds over the plain element), the first node it was copied from, whose register holds the same size; NULL for a node made from a declarator or a type name */
	unsigned param_array_quals;	/* C99 [const 3] in a parameter: qualifiers of the adjusted pointer */
	int param_array_static;		/* C99 [static 3] in a parameter */
	const struct fe_func_info *func;	/* FUNCTION */
	struct fe_record *record;	/* STRUCT, UNION, ENUM: shared tag information */
	unsigned forced_align;		/* __attribute__((aligned)) on a typedef: the alignment of the type, which replaces the natural one (lower or higher); 0 none */
	unsigned bit_width;		/* BITINT, UBITINT: the N of _BitInt(N), 1 to FE_BITINT_MAXWIDTH (2 at least for BITINT); 0 for every other kind */
	unsigned depth;			/* the levels of derivations and members below this type; 0 for a basic type, an enum and an incomplete record (fe_type_depth reads a struct or union through its record) */
};

/*
 * One member of a struct or union.
 */
struct fe_member {
	const char *name;		/* interned; NULL for an unnamed bit-field */
	const struct fe_type *type;
	uint64_t offset;		/* byte offset of the member, or of the bit-field's storage unit */
	unsigned bit_offset;		/* bit-field: first bit within the storage unit, from the least significant (a big endian target counts the unit's value, not its bytes) */
	unsigned bit_width;		/* bit-field width; 0 for an ordinary member */
	int is_bitfield;
	int is_anonymous;		/* unnamed member of struct/union type (C11; accepted as an extension in C89): its members are found through it */
	int is_flexible;		/* flexible array member (C99; accepted as an extension in C89): last member, array of unknown length */
	unsigned forced_align;		/* C11 _Alignas or __attribute__((aligned)) on the member */
	int is_packed;			/* __attribute__((packed)) on the member: it is placed as in a packed record, whatever the record */
	struct zc_loc loc;
	unsigned bit_unit;		/* bit-field: size in bytes (1, 2, 4 or 8) of the storage unit that is read and written whole */
	unsigned bit_avail;		/* bit-field: bytes of the storage unit from its start that the field may use when the unit reaches beyond them: past the record, into a member that is not a bit-field, or across a zero-width bit-field (the rest is not read or written); 0 when the whole unit may be used */
	const struct fe_attrs *attrs;	/* C23 standard attributes of the member ([[deprecated]], [[maybe_unused]]: deprecated, maybe_unused and their messages are read); NULL for none (arena) */
};

/*
 * The layout of a struct or union for a type whose alignment is below the
 * natural alignment of its tag (an aligned attribute of a typedef that lowers
 * it): one per alignment, kept in a list of the record.
 */
struct fe_record_agg {
	unsigned align;
	const struct ir_agg *agg;
	struct fe_record_agg *next;
};

/*
 * Tag information: what a struct, union or enum declares, shared by every type
 * that names the tag.
 */
struct fe_record {
	enum fe_type_kind kind;		/* FE_TY_STRUCT, FE_TY_UNION, FE_TY_ENUM */
	const char *tag;		/* interned; NULL for an anonymous one */
	int complete;			/* member list (or enumerator list) seen */
	int being_defined;		/* its member list (or enumerator list) is being read: a definition of the same tag inside it is a nested redefinition */
	uint64_t size;
	unsigned align;
	unsigned member_count;
	const struct fe_member *members;	/* arena, declaration order */
	int packed;			/* __attribute__((packed)); on an ENUM, its type is narrowed when it is completed */
	unsigned pack_align;		/* #pragma pack(N) active when the member list closed: 0 for default, else 1, 2, 4, 8 or 16 */
	unsigned forced_align;		/* __attribute__((aligned(n))) on the tag */
	int has_const_member;		/* any member (recursively) const: not a modifiable lvalue (6.2.2.1) */
	int has_flexible_member;	/* the last member is a flexible array */
	int enum_unsigned;		/* ENUM only: no enumerator is negative, so a bit-field of this type reads as unsigned */
	const struct ir_agg *agg;	/* built on first need by fe_type_agg, for the natural alignment of the tag only */
	struct fe_record_agg *aligned_aggs;	/* the layouts built by fe_type_agg for the lower alignments (arena) */
	const struct fe_type *type;	/* the unqualified type of this tag */
	struct zc_loc loc;
	const struct fe_type *enum_underlying;	/* ENUM only: the unqualified integer type the enum is compatible with, whose size, alignment, promotion and arithmetic it has (C23 6.7.3.3p2, p13, p16): the fixed underlying type, the type chosen when the enum is completed (unsigned int when its values fit int and none is negative), or the narrowest type that holds every value of a packed enum; NULL means int (an enum with a negative value whose values fit int, and one that is not complete yet) */
	int enum_fixed;			/* ENUM only: declared with an enum type specifier ": type" (C23 6.7.3.3p5), complete from that declaration on */
	int c23_tags;			/* made in C23: the tag compatibility rules of C23 6.2.7p1 and the same-scope redefinition of C23 6.7.3.4p1 apply to it */
	struct fe_attrs *attrs;		/* C23 standard attributes of the tag (after struct, union or enum): deprecated, nodiscard, maybe_unused and their messages are read; NULL for none (arena) */
	unsigned depth;			/* STRUCT, UNION: set when completed, 1 plus the deepest member type's depth; 0 while incomplete */
};


/*
 * Returns the shared unqualified basic type of kind.
 */
const struct fe_type *fe_type_basic(struct fe_ctx *ctx, enum fe_type_kind kind);

/*
 * Returns type with the qualifiers quals added.
 */
const struct fe_type *fe_type_qualified(struct fe_ctx *ctx, const struct fe_type *type, unsigned quals);

/*
 * Returns type with the alignment align, which the aligned attribute of a
 * typedef gives: it replaces the alignment of the type, lower or higher.
 */
const struct fe_type *fe_type_aligned(struct fe_ctx *ctx, const struct fe_type *type, unsigned align);

/*
 * Returns the type pointer to pointee.
 */
const struct fe_type *fe_type_pointer(struct fe_ctx *ctx, const struct fe_type *pointee);

/*
 * Returns the type array of length element (complete 0: unknown length).
 */
const struct fe_type *fe_type_array(struct fe_ctx *ctx, const struct fe_type *element, uint64_t length, int complete);

/*
 * Returns the type function returning ret with the parameter part info.
 */
const struct fe_type *fe_type_function(struct fe_ctx *ctx, const struct fe_type *ret, const struct fe_func_info *info);

/*
 * Returns the type that is type with the calling convention cc on the first
 * function type that stripping pointers and arrays from it reaches, or type
 * itself when no function type is reached (the caller tells the two apart by
 * comparing the returned pointer with type).
 *
 * The node of the function type is a copy with its own parameter part; the
 * pointers and arrays above it are rebuilt, and keep their qualifiers.
 */
const struct fe_type *fe_type_with_call_conv(struct fe_ctx *ctx, const struct fe_type *type, unsigned cc);

/*
 * Returns the first function type that stripping pointers and arrays from
 * type reaches, or NULL when there is none.
 */
const struct fe_type *fe_type_reached_function(const struct fe_type *type);

/*
 * Creates the incomplete tag information of a new struct, union or enum, with its type.
 */
struct fe_record *fe_record_new(struct fe_ctx *ctx, enum fe_type_kind kind, const char *tag, const struct zc_loc *loc);

/*
 * Completes a struct or union with its members and lays it out by the target's psABI rules: 0, or -1 after a diagnostic.
 */
int fe_record_complete(struct fe_ctx *ctx, struct fe_record *record, const struct fe_member *members, unsigned member_count);

/*
 * Char..ullong, bool, enum (C90 6.1.2.5 "integral types").
 */
int fe_type_is_integer(const struct fe_type *type);

/*
 * Tells whether type is an integral or floating type: 1 or 0.
 */
int fe_type_is_arithmetic(const struct fe_type *type);

/*
 * Tells whether type is arithmetic or a pointer: 1 or 0.
 */
int fe_type_is_scalar(const struct fe_type *type);

/*
 * Plain char by target.
 */
int fe_type_is_signed(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Tells whether a bit-field of type reads as signed: 1 or 0.  Like
 * fe_type_is_signed, except that an enum with no negative enumerator is
 * unsigned.
 */
int fe_type_bitfield_signed(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Tells whether the size of type is known: 1 or 0.
 */
int fe_type_is_complete(const struct fe_type *type);

/*
 * Not function.
 */
int fe_type_is_object(const struct fe_type *type);

/*
 * Diagnoses incomplete/function; returns 1 then.
 */
uint64_t fe_type_size(struct fe_ctx *ctx, const struct fe_type *type, const struct zc_loc *loc);

/*
 * Returns the alignment of type in bytes.
 */
unsigned fe_type_align(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Tells whether an atomic operation of size bytes on the object a pointer to
 * type names is done by one instruction, as far as the alignment decides: 1
 * or 0.  With 0 the operation calls the generic functions of the library.
 *
 * Every atomic operation but the __sync_ ones, which are instructions
 * whatever the alignment, and the lock-free queries ask here, so that they
 * agree.  The widest operation the CPU has is asked for apart
 * (zc_target_atomic_inline_max).
 */
int fe_type_atomic_is_inline(struct fe_ctx *ctx, const struct fe_type *type, uint64_t size);

/*
 * Returns the alignment __alignof__ gives a type: the preferred alignment,
 * which on i386 raises double, long long and their arrays and complex types
 * (outside a record) to their size, and is fe_type_align elsewhere.
 */
unsigned fe_type_preferred_align(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Returns the alignment a member of the struct or union record_type (or of
 * an unnamed member of it) has in its record: 1 in a packed record, raised
 * by an alignment asked for on the member.
 */
unsigned fe_member_align(struct fe_ctx *ctx, const struct fe_type *record_type, const struct fe_member *member);

/*
 * Integer conversion order: bool 0, char 1, short 2, int 3, long 4, llong 5.
 */
unsigned fe_type_rank(const struct fe_type *type);

/*
 * C90 6.1.2.6, qualifiers included.
 */
int fe_type_compatible(const struct fe_type *left, const struct fe_type *right);

/*
 * Tells whether the unqualified versions of two types are compatible: 1 or 0.
 */
int fe_type_compatible_unqualified(const struct fe_type *left, const struct fe_type *right);

/*
 * Precondition: compatible.
 */
const struct fe_type *fe_type_composite(struct fe_ctx *ctx, const struct fe_type *left, const struct fe_type *right);

/*
 * Integral promotion, 6.2.1.1.
 */
const struct fe_type *fe_type_promote(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Promotions + float->double, 6.3.2.2.
 */
const struct fe_type *fe_type_default_arg(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * 6.2.1.5.
 */
const struct fe_type *fe_type_usual_arith(struct fe_ctx *ctx, const struct fe_type *left, const struct fe_type *right);

/*
 * Array -> pointer, function -> pointer, 6.2.2.1.
 */
const struct fe_type *fe_type_decay(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Scalar IR type, or IR_BLK, or IR_VOID.
 */
enum ir_type fe_type_ir(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Struct/union/array layout leaves.
 */
const struct ir_agg *fe_type_agg(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Direct members, then through unnamed struct/union members (depth first, declaration order); *offset gets the total byte offset.
 */
const struct fe_member *fe_record_find_member(const struct fe_record *record, const char *name, uint64_t *offset);
unsigned fe_record_member_quals(const struct fe_record *record, const char *name);

/*
 * "pointer to const int" for diagnostics and tests.
 */
int fe_type_print(const struct fe_type *type, struct zc_buf *out);

/*
 * Any VLA in the derivation chain (C99 6.7.5), found by walking base and is_vla.
 */
int fe_type_is_variably_modified(const struct fe_type *type);

/*
 * FE_TY_COMPLEX_*.
 */
int fe_type_is_complex(const struct fe_type *type);

/*
 * Makes a new variable length array type of element (C99 6.7.5.2).
 *
 * element is a complete object type (possibly itself variably modified);
 * length is the sema'd size expression of integer type, or NULL for the
 * [*] of a prototype.  Every call makes a new node (array_complete 1,
 * is_vla 1, vla_length = length, array_length 0, vla_size_vreg 0), so two
 * declarations never share the run-time size.  The node is unqualified.
 * The caller has checked the constraints (block scope or prototype scope,
 * no linkage, not static); this function does not diagnose.  Never NULL.
 */
const struct fe_type *fe_type_vla(struct fe_ctx *ctx, const struct fe_type *element, struct fe_expr *length);

/*
 * The real type of a complex type (C99 6.2.5p11-13): float for
 * float _Complex, double for double _Complex, long double for
 * long double _Complex, unqualified.  type must be FE_TY_COMPLEX_* (its
 * qualifiers are ignored); any other kind is an internal error.
 */
const struct fe_type *fe_type_complex_part(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * The atomic type _Atomic(type) (C11 6.7.2.4): type with FE_QUAL_ATOMIC
 * added to its qualifiers (the other qualifiers kept).  type must not be
 * an array, a function or already atomic; the caller (the specifier or
 * qualifier parser) has diagnosed those, and this function returns type
 * unchanged for them.  The size of the result is the size of type; its
 * alignment is the size when the size is 1, 2, 4, 8 or 16 and otherwise
 * the alignment of type (fe_type_align applies this rule).
 */
const struct fe_type *fe_type_atomic(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * Returns the bit-precise integer type _BitInt(width), or unsigned
 * _BitInt(width) when is_unsigned is nonzero.
 *
 * Each width and signedness has one shared unqualified node (kind
 * FE_TY_BITINT or FE_TY_UBITINT, bit_width = width), made on first use in
 * ctx->bitint_types and kept for the translation unit, so two uses of the
 * same type compare equal as pointers.  The type lives in the smallest
 * container of 1, 2, 4 or 8 bytes that holds width bits, with that size and
 * alignment.  ctx must not be NULL.  The caller has checked the width
 * against the constraint (2 to FE_BITINT_MAXWIDTH for _BitInt, 1 to
 * FE_BITINT_MAXWIDTH for unsigned _BitInt) and diagnosed a violation; a
 * width outside that range here is an internal error.  Never returns NULL.
 *
 * Values referenced: [C23] 6.2.5p5 (a distinct type for each N),
 * 6.7.3.1p4 (the range of N), [X64] and [AAPCS64] (the container of
 * _BitInt(N) for N up to 64: the smallest integer type that holds it).
 */
const struct fe_type *fe_type_bitint(struct fe_ctx *ctx, unsigned width, int is_unsigned);

/*
 * Tells whether type is a bit-precise integer type, _BitInt(N) or unsigned
 * _BitInt(N), qualified or not: 1 or 0.  type must not be NULL.  An enum
 * is never bit-precise (its underlying type cannot be, C23 6.7.3.3p5).
 *
 * Values referenced: [C23] 6.2.5p5 (bit-precise integer types).
 */
int fe_type_is_bitint(const struct fe_type *type);

/*
 * Tells whether type is __int128 or unsigned __int128, qualified or not:
 * 1 or 0.  type must not be NULL.
 */
int fe_type_is_int128(const struct fe_type *type);

/*
 * Returns a key that orders the integer conversion ranks of the target.
 *
 * type is an integer type, qualified or not: bool, a character, standard
 * integer, enumerated or bit-precise type (any other kind is an internal
 * error); ctx gives the target's widths.  A greater key is a greater rank
 * and equal keys are equal ranks.  The key orders by width first (the
 * width of the type on this target, so it changes with the data model),
 * then a standard type above a bit-precise type of the same width, then
 * the order of the standard types (bool, char, short, int, long, long
 * long) among standard types of the same width, as long and long long on
 * an LP64 target.  An unsigned type has the key of its signed partner
 * (unsigned _BitInt(1), which has none, has the key of its width); plain
 * char, signed char and unsigned char share one key; bool is below every
 * other standard type; an enum has the key of its compatible integer type
 * (enum_underlying, or int).  There is no error.
 *
 * Values referenced: [C23] 6.3.1.1p1 (the integer conversion rank),
 * 6.7.3.3p2, p13 and p16 (the compatible type of an enumeration).
 */
unsigned fe_type_rank_key(struct fe_ctx *ctx, const struct fe_type *type);

/*
 * The scope of one variable length array declaration (C99 6.8.6.1,
 * 6.8.4.2): it begins at the declaration and ends at the end of the
 * enclosing block.  The nodes of a function form a tree through parent;
 * a jump from a statement whose innermost node is G to a label whose
 * innermost node is L is allowed exactly when L is NULL or an ancestor of
 * G or G itself (the jump enters no variable length array's scope), and
 * the code restores the stack to the position saved before the variable
 * length array at depth L->depth + 1 (none when the depths are equal).
 * Allocated in the context's arena by the declaration's parser; lives
 * until the end of the translation unit.
 */
struct fe_vla_scope {
	const struct fe_vla_scope *parent;	/* the enclosing one, NULL for the outermost */
	unsigned depth;			/* 1 for the outermost, parent->depth + 1 otherwise */
};

/*
 * One statement expression open while a function body is parsed, linked
 * to the one around it: a jump may leave it but not enter it.
 */
struct fe_stmt_expr_scope {
	const struct fe_stmt_expr_scope *parent;	/* the enclosing one, NULL for the outermost */
};

/*
 * What a declared identifier denotes.
 */
enum fe_symbol_kind {
	FE_SYM_OBJECT, FE_SYM_FUNCTION, FE_SYM_TYPEDEF, FE_SYM_ENUM_CONST, FE_SYM_TAG, FE_SYM_LABEL
};

/*
 * The storage-class specifier of a declaration. _Thread_local (C11) is not a
 * storage class here: it is a declaration-specifier flag combined with extern
 * or static.
 */
enum fe_storage {
	FE_SC_NONE, FE_SC_TYPEDEF, FE_SC_EXTERN, FE_SC_STATIC, FE_SC_AUTO, FE_SC_REGISTER
};
/* _Thread_local (C11) is not a storage class here: it is fe_declspec.is_thread_local, combined with extern or static. */

/*
 * The linkage of an identifier (C90 6.1.2.2).
 */
enum fe_linkage {
	FE_LINK_NONE, FE_LINK_INTERNAL, FE_LINK_EXTERNAL
};

/*
 * The kinds of scope (C90 6.1.2.1).
 */
enum fe_scope_kind {
	FE_SCOPE_FILE, FE_SCOPE_BLOCK, FE_SCOPE_PROTOTYPE
};

/*
 * The priorities of constructor and destructor: the default one, which a
 * function without a priority has too, and the highest of those GCC keeps
 * for the implementation (0 to 100).
 */
#define FE_INIT_PRIORITY_DEFAULT	65535U
#define FE_INIT_PRIORITY_RESERVED	100U

/*
 * What the words of target ask of a function, read from the first to the last.
 *
 * The bits are the words that take the floating-point registers away.  A
 * later word that needs the registers takes such a word back, also one of an
 * options pragma in force.
 */
struct fe_target {
	unsigned lost;			/* FE_TARGET_*: the words in force at the end */
	unsigned restored;		/* FE_TARGET_*: the words taken back and not asked for again */
	struct zc_loc loc;		/* the attribute that gave lost its last word */
	const char *shown;		/* the name of that attribute in a diagnostic */
};

#define FE_TARGET_GENERAL	0x1U	/* general-regs-only */
#define FE_TARGET_NO_SSE	0x2U	/* no-sse (x86_64) */
#define FE_TARGET_NO_SSE2	0x4U	/* no-sse2 (x86_64) */
#define FE_TARGET_NO_FP		0x8U	/* +nofp (arm64) */
#define FE_TARGET_NO_SIMD	0x10U	/* +nosimd (arm64) */

/*
 * One target state saved by #pragma GCC push_options (arena).
 */
struct fe_target_saved {
	struct fe_target target;
	struct fe_target_saved *next;	/* the one saved before; NULL at the first */
};

/*
 * What an attribute was written on, for the attributes that only some
 * declarations take.
 */
enum fe_entity_place {
	FE_PLACE_EXTERNAL_FUNCTION,
	FE_PLACE_EXTERNAL_OBJECT,
	FE_PLACE_INTERNAL_FUNCTION,
	FE_PLACE_INTERNAL_OBJECT,
	FE_PLACE_STATIC_LOCAL,		/* a block's static object, which has no linkage */
	FE_PLACE_AUTOMATIC,		/* a block's object of automatic storage */
	FE_PLACE_TYPEDEF,
	FE_PLACE_PARAMETER,
	FE_PLACE_ENUMERATOR,
	FE_PLACE_LABEL,
	FE_PLACE_MEMBER,		/* a member or a bit-field */
	FE_PLACE_TAG			/* a struct, union or enum being defined */
};

/*
 * One visibility saved by #pragma GCC visibility push (arena); the latest one
 * is in force until its pop.
 */
struct fe_visibility_saved {
	unsigned visibility;			/* ZC_STV_* */
	struct fe_visibility_saved *next;	/* the one pushed before; NULL at the first */
};

/*
 * One packing alignment saved by #pragma pack(push, ...) (arena).
 */
struct fe_pack_saved {
	const char *id;				/* interned identifier, or NULL when pushed without one */
	unsigned align;				/* saved pack_align (0 for default) */
	struct fe_pack_saved *next;		/* the entry pushed before; NULL at the bottom */
};

/*
 * Attributes collected from __attribute__ lists and, in C23, from the
 * standard attributes in [[ ]] (C23 6.7.13).  Zero means no attribute.
 */
struct fe_attrs {
	int packed;
	unsigned aligned;		/* 0 none; else power of two */
	int weak;
	int has_visibility;
	unsigned visibility;		/* ZC_STV_* */
	int visibility_conflict;	/* two visibilities that differ were merged in and the first was kept: the declaration reports the error */
	const char *section;		/* interned, or NULL */
	const char *alias;		/* interned; the target of alias("..."), or NULL */
	int used;
	int retain;			/* __attribute__((retain)): marks the section with SHF_GNU_RETAIN */
	int persistent;			/* __attribute__((persistent)): as written, until the declaration decides whether it places the object in .persistent; 0 once it does not */
	int persistent_after_section;	/* a section attribute was written before persistent, so the section wins */
	int noreturn;			/* __attribute__((noreturn)), [[noreturn]] or [[_Noreturn]] */
	int deprecated;			/* [[deprecated]] (C23 6.7.13.5): a use of the name warns */
	const char *deprecated_message;	/* the string of [[deprecated("...")]], interned without quotes; NULL without one */
	int nodiscard;			/* [[nodiscard]] (C23 6.7.13.3): discarding the result of a call warns */
	const char *nodiscard_message;	/* the string of [[nodiscard("...")]], interned without quotes; NULL without one */
	int maybe_unused;		/* [[maybe_unused]] (C23 6.7.13.4): no unused warning */
	int std_noreturn;		/* the standard attribute [[noreturn]] or [[_Noreturn]] only, not __attribute__((noreturn)) nor the _Noreturn specifier: for the rule of the first declaration (C23 6.7.13.7p3) */
	int constructor;		/* __attribute__((constructor)): the function runs before main */
	int noinline;			/* __attribute__((noinline)): the function body is never copied into a caller */
	int always_inline;		/* __attribute__((always_inline)): the function body is copied into every caller */
	int gnu_inline;			/* __attribute__((gnu_inline)): inline has the meaning it had before C99, which only a static function shares */
	int destructor;			/* __attribute__((destructor)): the function runs after main */
	int returns_twice;		/* __attribute__((returns_twice)): a function that calls it keeps its locals in memory */
	int has_constructor_priority;	/* constructor(N) was written: N is constructor_priority */
	unsigned constructor_priority;	/* the N of constructor(N), 0 to 65535 */
	int has_destructor_priority;	/* destructor(N) was written: N is destructor_priority */
	unsigned destructor_priority;	/* the N of destructor(N), 0 to 65535 */
	unsigned call_conv;		/* __attribute__((ms_abi)) or ((sysv_abi)): FE_CC_*; FE_CC_NONE when neither */
	int call_conv_conflict;		/* both ms_abi and sysv_abi were merged in: the declaration reports the error */
	int fallthrough;		/* __attribute__((fallthrough)): means something only in a statement made of attributes, so it is not merged into a declaration */
	int assume;			/* __attribute__((assume(e))): means something only in a statement made of attributes, where e was read and dropped */
	struct fe_target target;	/* __attribute__((target("..."))), and #pragma GCC target on the symbol of a function */
};

/*
 * What one declared identifier denotes in one scope (arena).
 */
struct fe_symbol {
	const char *name;		/* interned */
	enum fe_symbol_kind kind;
	const struct fe_type *type;	/* OBJECT, FUNCTION, TYPEDEF; ENUM_CONST: the constant's type (int before C23; in C23 the type the rules of 6.7.3.3 give it, the enumerated type once the enum is complete) */
	enum fe_storage storage;
	enum fe_linkage linkage;
	struct zc_loc loc;
	struct fe_symbol *entity;	/* external/internal linkage: the TU-wide entity (may be self) */
	int defined;			/* function body or object definition seen */
	int tentative;			/* file-scope tentative definition seen (6.7.2) */
	int has_initializer;
	int is_param;
	int is_inline;			/* E1 inline function (C99 inline semantics in C99/C17) */
	int is_noreturn;		/* C11 _Noreturn or __attribute__((noreturn)) */
	int is_thread_local;		/* C11 _Thread_local */
	unsigned alignas;		/* C11 _Alignas: required alignment, 0 none */
	int used;			/* referenced */
	int is_root;			/* FUNCTION entity with internal linkage: something outside every function refers to it */
	int is_reached;			/* FUNCTION entity: a function made in any case, or a reference outside every function, leads to it (set when the unit is complete) */
	int address_taken;		/* & applied, or array/aggregate escaping (sets the slot flag) */
	int implicit;			/* implicitly declared function (6.3.2.2) */
	int inline_external;		/* FUNCTION entity, C99 6.7.4p7: some file-scope declaration lacked inline or said extern, so an inline definition is an external definition */
	uint64_t enum_value;		/* ENUM_CONST: the constant's value in its type, sign- or zero-extended from the type's width to 64 bits; the low half when the type has 128 bits */
	int enum_negative;		/* ENUM_CONST: the value is below zero, which enum_value alone does not tell when the type has 128 bits */
	struct fe_record *record;	/* TAG */
	struct fe_function *function;	/* FUNCTION entity with a definition: the parsed body, kept until the end of the translation unit */
	struct fe_attrs attrs;
	/* code generation */
	uint32_t ir_symbol;		/* module symbol index + 1; 0 none yet */
	uint32_t slot;			/* local auto object: frame slot index + 1; 0 none yet */
	uint32_t label_block;		/* LABEL: IR block index + 1 */
	int label_defined;		/* LABEL */
	struct fe_symbol *label_function;	/* LABEL whose address was taken (&&label): the function it is in; the value of the address is that function's address plus label_ordinal */
	unsigned label_ordinal;		/* LABEL whose address was taken: 1 for the first of the function, in the order the addresses are first taken */
	const struct fe_vla_scope *vla_scope;	/* LABEL: the innermost variable length array in scope where it is defined, NULL for none (C99 6.8.6.1) */
	const struct fe_stmt_expr_scope *stmt_expr_scope;	/* LABEL: the innermost statement expression it is defined in, NULL for none */
	struct fe_symbol *shadowed;	/* same name in the enclosing scope (lookup chain) */
	int is_constexpr;		/* OBJECT declared constexpr (C23 6.7.2): a named constant (6.6p7) whose value is constexpr_init */
	const struct fe_init *constexpr_init;	/* OBJECT with is_constexpr: the checked initializer, the source of the named constant's value (items converted to the member types; a part with no item is zero); NULL otherwise */
	const char *asm_register;	/* register OBJECT of a block: the canonical register its asm label names, or NULL */
	const char *asm_name;		/* interned; the symbol name from an asm label, or NULL; kept on the entity, so every declaration of the identifier shares it */
	int predeclared;		/* TYPEDEF declared by the compiler (__int128_t, __uint128_t): a compatible redeclaration is accepted */
	int in_own_initializer;		/* the identifier of an underspecified declaration (auto type inference or constexpr, C23 6.7.1p12) while its initializer is parsed: it hides the outer name and a use of it is an error (C23 6.2.1p7); 0 once the definition is complete */
};

/*
 * One scope: the ordinary and tag name spaces declared in it.
 */
struct fe_scope {
	enum fe_scope_kind kind;
	struct fe_scope *parent;
	unsigned depth;			/* file scope 0 */
	struct zc_hash ordinary;	/* name -> struct fe_symbol * (objects, functions, typedefs, enum constants) */
	struct zc_hash tags;		/* name -> struct fe_symbol * (FE_SYM_TAG) */
};


/*
 * Opens a new innermost scope.
 */
void fe_scope_push(struct fe_ctx *ctx, enum fe_scope_kind kind);

/*
 * Closes the innermost scope; its symbols stay in the arena.
 */
void fe_scope_pop(struct fe_ctx *ctx);

/*
 * Ordinary name space, innermost first.
 */
struct fe_symbol *fe_scope_lookup(struct fe_ctx *ctx, const char *name);

/*
 * Only the innermost scope.
 */
struct fe_symbol *fe_scope_lookup_current(struct fe_ctx *ctx, const char *name);

/*
 * Looks a tag up, innermost first, or in the innermost scope only: the tag symbol or NULL.
 */
struct fe_symbol *fe_scope_lookup_tag(struct fe_ctx *ctx, const char *tag, int current_only);

/*
 * New symbol in the innermost scope; does not check redeclaration.
 */
struct fe_symbol *fe_scope_declare(struct fe_ctx *ctx, const char *name, enum fe_symbol_kind kind, const struct zc_loc *loc);

/*
 * Declares the tag of record in the innermost scope.
 */
struct fe_symbol *fe_scope_declare_tag(struct fe_ctx *ctx, struct fe_record *record, const struct zc_loc *loc);

/*
 * TU-wide entity with linkage, or NULL.
 */
struct fe_symbol *fe_scope_entity(struct fe_ctx *ctx, const char *name);

/*
 * Records entity as the translation unit's entity of its name (C90 6.1.2.2).
 */
void fe_scope_set_entity(struct fe_ctx *ctx, struct fe_symbol *entity);

/*
 * Function-wide label, created on first mention.
 */
struct fe_symbol *fe_label_lookup(struct fe_ctx *ctx, const char *name, const struct zc_loc *loc);
struct fe_symbol *fe_label_declare_local(struct fe_ctx *ctx, const char *name, const struct zc_loc *loc);

/*
 * The typedef-name rule of 6.5.6.
 */
int fe_is_typedef_name(struct fe_ctx *ctx, const char *name);

/*
 * The kinds of expression nodes.
 */
enum fe_expr_kind {
	FE_E_INT,		/* integer constant: int_value */
	FE_E_FLOAT,		/* floating constant: float_value */
	FE_E_STRING,		/* string literal: string */
	FE_E_IDENT,		/* identifier: name, then symbol after sema */
	FE_E_CALL,		/* left(args) */
	FE_E_INDEX,		/* left[right]; sema rewrites to DEREF(ADD) */
	FE_E_MEMBER,		/* left.member_name */
	FE_E_ARROW,		/* left->member_name */
	FE_E_POST_INC, FE_E_POST_DEC, FE_E_PRE_INC, FE_E_PRE_DEC,
	FE_E_ADDR, FE_E_DEREF, FE_E_POS, FE_E_NEG, FE_E_BITNOT, FE_E_NOT,
	FE_E_SIZEOF_EXPR, FE_E_SIZEOF_TYPE,
	FE_E_CAST,		/* (type_operand) left */
	FE_E_BINARY,		/* left op right: op is FE_P_STAR .. FE_P_PIPE */
	FE_E_ANDAND, FE_E_OROR,
	FE_E_COND,		/* left ? right : third */
	FE_E_ASSIGN,		/* left = right */
	FE_E_COMPOUND,		/* left op= right: op is the binary operator */
	FE_E_COMMA,
	FE_E_CONVERT,		/* implicit conversion inserted by sema: left to type */
	FE_E_VA_START, FE_E_VA_ARG, FE_E_VA_END, FE_E_VA_COPY,
	FE_E_BUILTIN_CALL,	/* E1 function-like builtins: builtin */
	FE_E_OFFSETOF,		/* folded to FE_E_INT by sema */
	/* C99 and C11 */
	FE_E_COMPOUND_LITERAL,	/* (type_operand){ init } */
	FE_E_GENERIC,		/* _Generic(left, associations) */
	FE_E_ALIGNOF,		/* _Alignof(type_operand): folded to FE_E_INT */
	FE_E_FUNC_NAME,		/* __func__: the function's name as a static const char array */
	FE_E_SIZEOF_VLA,	/* sizeof of a variable length array: evaluated at run time */
	/* C23 */
	FE_E_NULLPTR,		/* nullptr (C23 6.4.4.6): type nullptr_t, a null pointer constant */
	/* GNU */
	FE_E_STMT_EXPR,		/* ({ block }): body; left is the value of its last expression statement (past trailing null statements and through labels) after sema, NULL for void */
	FE_E_REAL,		/* __real__ left: the real part of a complex operand, an lvalue when the operand is */
	FE_E_IMAG,		/* __imag__ left: the imaginary part of a complex operand, an lvalue when the operand is */
	FE_E_LABEL_ADDR		/* &&label: symbol is the label; the value is the address of the function plus the label's ordinal */
};

/*
 * One association of a _Generic selection (C11 6.5.1.1).
 */
struct fe_generic_assoc {
	const struct fe_type *type;	/* NULL for default */
	struct fe_expr *expr;
};

/*
 * The function-like builtins of the extensions and of <stdatomic.h>.
 */
enum fe_builtin {
	FE_BUILTIN_NONE,
	FE_BUILTIN_BSWAP16, FE_BUILTIN_BSWAP32, FE_BUILTIN_BSWAP64,
	FE_BUILTIN_ROTATELEFT8, FE_BUILTIN_ROTATELEFT16, FE_BUILTIN_ROTATELEFT32, FE_BUILTIN_ROTATELEFT64,
	FE_BUILTIN_ROTATERIGHT8, FE_BUILTIN_ROTATERIGHT16, FE_BUILTIN_ROTATERIGHT32, FE_BUILTIN_ROTATERIGHT64,
	FE_BUILTIN_BITREVERSE8, FE_BUILTIN_BITREVERSE16, FE_BUILTIN_BITREVERSE32, FE_BUILTIN_BITREVERSE64,
	FE_BUILTIN_INFF, FE_BUILTIN_INF, FE_BUILTIN_INFL,
	FE_BUILTIN_HUGE_VALF, FE_BUILTIN_HUGE_VAL, FE_BUILTIN_HUGE_VALL,
	FE_BUILTIN_NANF, FE_BUILTIN_NAN, FE_BUILTIN_NANL,
	FE_BUILTIN_NANSF, FE_BUILTIN_NANS, FE_BUILTIN_NANSL,
	FE_BUILTIN_ALLOCA,
	FE_BUILTIN_ALLOCA_WITH_ALIGN,
	FE_BUILTIN_LAUNDER,
	FE_BUILTIN_EXPECT,	/* __builtin_expect(e, c): value of e */
	FE_BUILTIN_CONSTANT_P,	/* __builtin_constant_p(e): folded by sema to the int 1 when e is a constant, else 0; e is never evaluated */
	/* GNU stack and arithmetic builtins */
	FE_BUILTIN_FRAME_ADDRESS, FE_BUILTIN_RETURN_ADDRESS, FE_BUILTIN_UNWIND_INIT, FE_BUILTIN_CLEAR_CACHE,
	/* __builtin_extract_return_addr(p) and __builtin_frob_return_addr(p): the pointer p as a void pointer, since the return address of every target is the address as it is */
	FE_BUILTIN_EXTRACT_RETURN_ADDR, FE_BUILTIN_FROB_RETURN_ADDR,
	FE_BUILTIN_ADD_OVERFLOW, FE_BUILTIN_SUB_OVERFLOW, FE_BUILTIN_MUL_OVERFLOW,
	FE_BUILTIN_TYPED_OVERFLOW,
	FE_BUILTIN_ADD_OVERFLOW_P, FE_BUILTIN_SUB_OVERFLOW_P, FE_BUILTIN_MUL_OVERFLOW_P,
	/* C11 atomics for <stdatomic.h> */
	FE_BUILTIN_ATOMIC_LOAD, FE_BUILTIN_ATOMIC_STORE, FE_BUILTIN_ATOMIC_EXCHANGE,
	FE_BUILTIN_ATOMIC_CMPXCHG_STRONG, FE_BUILTIN_ATOMIC_CMPXCHG_WEAK,
	FE_BUILTIN_ATOMIC_FETCH_ADD, FE_BUILTIN_ATOMIC_FETCH_SUB, FE_BUILTIN_ATOMIC_FETCH_AND,
	FE_BUILTIN_ATOMIC_FETCH_OR, FE_BUILTIN_ATOMIC_FETCH_XOR,
	FE_BUILTIN_ATOMIC_THREAD_FENCE, FE_BUILTIN_ATOMIC_SIGNAL_FENCE, FE_BUILTIN_ATOMIC_IS_LOCK_FREE,
	/* GNU spellings: op_fetch returns the new value; CMPXCHG_N takes the weak flag as its fourth argument */
	FE_BUILTIN_ATOMIC_ADD_FETCH, FE_BUILTIN_ATOMIC_SUB_FETCH, FE_BUILTIN_ATOMIC_AND_FETCH,
	FE_BUILTIN_ATOMIC_OR_FETCH, FE_BUILTIN_ATOMIC_XOR_FETCH, FE_BUILTIN_ATOMIC_CMPXCHG_N,
	/* C99 complex: __zcc_complex(re, im), the value re + im*i, a constant expression when both are */
	FE_BUILTIN_COMPLEX,
	/* C23 <stddef.h> unreachable(): __zcc_unreachable(), no argument, type void; reaching it is undefined (C23 7.21.1) */
	FE_BUILTIN_UNREACHABLE,
	/* __builtin_trap(): no argument, type void; the target's trapping instruction, after which control never goes on */
	FE_BUILTIN_TRAP,
	/* __builtin_debugtrap(): no argument, type void; a trap that continues when handled */
	FE_BUILTIN_DEBUGTRAP,
	/* __builtin_ia32_pause(): no argument, type void; x86 pause instruction */
	FE_BUILTIN_IA32_PAUSE,
	/* __builtin_flt_rounds(): no argument, type int; current rounding direction */
	FE_BUILTIN_FLT_ROUNDS,
	/* __builtin_clz and its relatives: counted with integer operations of the IR; the L and LL forms take unsigned long and unsigned long long (int, long and long long for ffs); the 15 are kept in this order and in a row, since the front end finds the family and the width from the distance to CLZ */
	FE_BUILTIN_CLZ, FE_BUILTIN_CLZL, FE_BUILTIN_CLZLL,
	FE_BUILTIN_CTZ, FE_BUILTIN_CTZL, FE_BUILTIN_CTZLL,
	FE_BUILTIN_POPCOUNT, FE_BUILTIN_POPCOUNTL, FE_BUILTIN_POPCOUNTLL,
	FE_BUILTIN_PARITY, FE_BUILTIN_PARITYL, FE_BUILTIN_PARITYLL,
	FE_BUILTIN_FFS, FE_BUILTIN_FFSL, FE_BUILTIN_FFSLL,
	FE_BUILTIN_CLRSB, FE_BUILTIN_CLRSBL, FE_BUILTIN_CLRSBLL,
	/* __builtin_memcpy and the other functions of <string.h>: a call of the function of the same name, with the block copy or fill in place of a memcpy or memset of constant length */
	FE_BUILTIN_MEMCPY, FE_BUILTIN_MEMMOVE, FE_BUILTIN_MEMSET, FE_BUILTIN_MEMCMP, FE_BUILTIN_MEMCHR,
	FE_BUILTIN_STRLEN, FE_BUILTIN_STRCMP, FE_BUILTIN_STRNCMP, FE_BUILTIN_STRCPY, FE_BUILTIN_STRNCPY,
	FE_BUILTIN_STRCAT, FE_BUILTIN_STRNCAT, FE_BUILTIN_STRCHR, FE_BUILTIN_STRRCHR, FE_BUILTIN_STRSTR,
	FE_BUILTIN_STRSPN, FE_BUILTIN_STRCSPN, FE_BUILTIN_STRPBRK,
	FE_BUILTIN_MALLOC, FE_BUILTIN_CALLOC, FE_BUILTIN_REALLOC, FE_BUILTIN_FREE,
	FE_BUILTIN_ABORT, FE_BUILTIN_EXIT, FE_BUILTIN__EXIT,
	FE_BUILTIN_ABS, FE_BUILTIN_LABS, FE_BUILTIN_LLABS,
	FE_BUILTIN_PRINTF, FE_BUILTIN_FPRINTF, FE_BUILTIN_SPRINTF, FE_BUILTIN_SNPRINTF, FE_BUILTIN_VSNPRINTF,
	FE_BUILTIN_PUTS, FE_BUILTIN_PUTCHAR, FE_BUILTIN_STRDUP, FE_BUILTIN_STRNDUP,
	/* __builtin_expect_with_probability(e, c, p) is typed as __builtin_expect(e, c) once p is known to be a constant */
	FE_BUILTIN_EXPECT_PROBABILITY,
	/* __builtin_assume_aligned(p, a[, m]): the pointer p as a void pointer; the alignment is not used */
	FE_BUILTIN_ASSUME_ALIGNED,
	/* __builtin_assume(e): type void; e is not evaluated */
	FE_BUILTIN_ASSUME,
	/* __builtin_prefetch(p[, rw[, locality]]): type void; p is evaluated and the hint dropped */
	FE_BUILTIN_PREFETCH,
	/* __builtin_object_size(p, t) and __builtin_dynamic_object_size(p, t): folded by sema to a size_t constant; p is never evaluated */
	FE_BUILTIN_OBJECT_SIZE, FE_BUILTIN_DYNAMIC_OBJECT_SIZE,
	/* __builtin_cpu_init(): type void, no code; __builtin_cpu_supports("f") and __builtin_cpu_is("c"): folded by sema to the int 0 */
	FE_BUILTIN_CPU_INIT, FE_BUILTIN_CPU_SUPPORTS, FE_BUILTIN_CPU_IS,
	/* __builtin_ plus the name of a function of <math.h> (and its f and l forms): a call of that function; call->name says which */
	FE_BUILTIN_LIBM,
	/* The classification macros of <math.h>, as inline operations of the IR on the bits and the value of the argument */
	FE_BUILTIN_ISNAN, FE_BUILTIN_ISINF, FE_BUILTIN_ISFINITE, FE_BUILTIN_ISNORMAL,
	FE_BUILTIN_SIGNBIT, FE_BUILTIN_SIGNBITF, FE_BUILTIN_SIGNBITL, FE_BUILTIN_ISINF_SIGN, FE_BUILTIN_FPCLASSIFY,
	FE_BUILTIN_ISGREATER, FE_BUILTIN_ISGREATEREQUAL, FE_BUILTIN_ISLESS, FE_BUILTIN_ISLESSEQUAL,
	FE_BUILTIN_ISLESSGREATER, FE_BUILTIN_ISUNORDERED,
	/* fabs and copysign: the sign bit is cleared or copied in memory */
	FE_BUILTIN_FABS, FE_BUILTIN_FABSF, FE_BUILTIN_FABSL,
	FE_BUILTIN_COPYSIGN, FE_BUILTIN_COPYSIGNF, FE_BUILTIN_COPYSIGNL,
	/* __builtin_choose_expr(c, a, b): the one of a and b that the integer constant c selects; the other is not typed */
	FE_BUILTIN_CHOOSE_EXPR,
	/* __atomic_fetch_nand and __atomic_nand_fetch (p, v, order): the object becomes ~(old & v) */
	FE_BUILTIN_ATOMIC_FETCH_NAND, FE_BUILTIN_ATOMIC_NAND_FETCH,
	/* __atomic_load, _store, _exchange and _compare_exchange: the GNU generic forms, which move the values through pointers */
	FE_BUILTIN_ATOMIC_LOAD_TO, FE_BUILTIN_ATOMIC_STORE_FROM, FE_BUILTIN_ATOMIC_EXCHANGE_TO, FE_BUILTIN_ATOMIC_CMPXCHG_FROM,
	/* __atomic_test_and_set(p, order) and __atomic_clear(p, order), which work on one byte */
	FE_BUILTIN_ATOMIC_TEST_AND_SET, FE_BUILTIN_ATOMIC_CLEAR,
	/* a __sync_ name as it is looked up; sema turns the call into the operation the name does */
	FE_BUILTIN_SYNC,
	/* __sync_bool_compare_and_swap and __sync_val_compare_and_swap (p, old, new) */
	FE_BUILTIN_SYNC_BOOL_CAS, FE_BUILTIN_SYNC_VAL_CAS,
	FE_BUILTIN_COUNT
};

/*
 * A string literal's element values in target order (arena).
 */
struct fe_string {
	const unsigned char *bytes;	/* element bytes in target order incl. the terminating zero */
	size_t element_count;
	unsigned element_size;		/* 1, or the size of wchar_t, char16_t or char32_t */
	int wide;			/* L prefix */
	enum fe_char_kind char_kind;	/* prefix; decides the element type (char, wchar_t, char16_t, char32_t) */
	uint32_t ir_symbol;		/* module symbol index + 1 once emitted; 0 before */
	int big_endian;			/* the byte order of the elements */
};

/*
 * One designator step of __builtin_offsetof: .member or [constant].
 */
struct fe_designator {
	const char *member;		/* NULL for an index step */
	struct fe_expr *index;
};

/*
 * One expression node (arena). Sema fills in the type and the lvalue flag and
 * inserts conversion nodes.
 */
struct fe_expr {
	enum fe_expr_kind kind;
	enum fe_punct op;		/* BINARY, COMPOUND */
	struct zc_loc loc;
	const struct fe_type *type;	/* after sema; NULL before */
	int is_lvalue;			/* after sema */
	int is_bitfield;		/* MEMBER/ARROW naming a bit-field */
	int parenthesized;		/* for warnings only */
	int from_system_header;		/* the prefix operators: the operator's token comes from a system header */
	int gnu_alignof;		/* ALIGNOF: written __alignof__ or __alignof, which gives the preferred alignment (and the declared one of an object or member) */
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *third;
	struct fe_expr **args;		/* CALL, BUILTIN_CALL: arena array */
	unsigned arg_count;
	const char *name;		/* IDENT */
	struct fe_symbol *symbol;	/* IDENT after sema */
	const char *member_name;	/* MEMBER, ARROW */
	const struct fe_member *member;	/* after sema */
	uint64_t member_offset;		/* after sema: total offset of member from the start of the record (through anonymous members) */
	const struct fe_type *type_operand;	/* CAST, SIZEOF_TYPE, VA_ARG, OFFSETOF */
	struct fe_expr *typeof_operand;	/* CAST, SIZEOF_TYPE: the operand of a typeof of a variably modified type in the type name's specifiers; evaluated before the type name's own sizes (C23 6.7.3.6); NULL when none */
	uint64_t int_value;		/* INT (bits of the type) */
	enum fe_int_const_type int_type;	/* INT from an integer constant: its type by the suffix rules */
	unsigned int_bit_width;		/* INT of FE_ICT_BITINT or FE_ICT_UBITINT: the N of its _BitInt(N) type; 0 otherwise */
	int is_char_constant;		/* INT from a character constant: type int, or the prefix's type */
	enum fe_char_kind char_kind;	/* INT from a character constant: its prefix */
	struct zc_fp float_value;	/* FLOAT */
	enum fe_float_const_type float_type;	/* FLOAT */
	struct fe_string *string;	/* STRING */
	enum fe_builtin builtin;
	struct fe_designator *designators;	/* OFFSETOF */
	unsigned designator_count;
	struct fe_init *init;		/* COMPOUND_LITERAL (C99) */
	struct fe_symbol *literal_object;	/* COMPOUND_LITERAL: the unnamed object (C99 6.5.2.5) */
	struct fe_generic_assoc *assocs;	/* GENERIC (C11) */
	unsigned assoc_count;
	struct fe_stmt *body;		/* STMT_EXPR: the FE_S_COMPOUND of the statement expression */
	unsigned value_item;		/* STMT_EXPR with left: the index in body of the item that gives the value, after sema */
};

/*
 * The kinds of statement nodes.
 */
enum fe_stmt_kind {
	FE_S_NULL, FE_S_EXPR, FE_S_COMPOUND, FE_S_DECL,
	FE_S_IF, FE_S_SWITCH, FE_S_WHILE, FE_S_DO, FE_S_FOR,
	FE_S_GOTO, FE_S_CONTINUE, FE_S_BREAK, FE_S_RETURN,
	FE_S_LABEL, FE_S_CASE, FE_S_DEFAULT,
	FE_S_ASM,		/* an asm statement (fe_asm.c); inline_asm holds it */
	FE_S_OMP			/* an OpenMP construct or stand-alone directive (fe_omp.h); only with fe_options.openmp */
};

/*
 * One case or default of a switch, recorded while parsing the body.
 */
struct fe_case {
	uint64_t value;			/* converted to the promoted controlling type (6.6.4.2), wrapped to 64 bits */
	uint64_t last;			/* the upper end of a range case LOW ... HIGH (GNU), converted as value is; value itself for one value */
	int is_default;
	int is_empty;			/* a range whose upper end is below its lower end: no value reaches it, but its label is still generated */
	struct fe_stmt *stmt;		/* the FE_S_CASE / FE_S_DEFAULT statement */
	uint32_t block;			/* IR block + 1, set by irgen */
};

/*
 * The cases of one switch statement.
 */
struct fe_switch_info {
	const struct fe_type *control_type;	/* promoted type of the controlling expression */
	struct zc_vec cases;		/* struct fe_case, source order */
	int has_default;
};

/*
 * One local declaration with its initializer.
 */
struct fe_local_decl {
	struct fe_symbol *symbol;
	struct fe_init *init;		/* NULL without an initializer */
	struct fe_expr *typeof_expr;	/* the typeof operand expression of a variably modified type in the declaration specifiers, evaluated before the declaration (C23 6.7.3.6p4); NULL for none */
};

/*
 * The flags of an asm statement (struct fe_asm).
 */
#define FE_ASM_VOLATILE		1U	/* volatile, __volatile or __volatile__ was written */
#define FE_ASM_BASIC		2U	/* no colon: the text is written as it is and there are no operands */
#define FE_ASM_MEMORY		4U	/* the "memory" clobber */

/*
 * The flags of one operand of an asm statement.
 */
#define FE_ASM_OPD_OUTPUT	1U	/* in the output list ('=' or '+') */
#define FE_ASM_OPD_INOUT	2U	/* '+': read and written */
#define FE_ASM_OPD_EARLY	4U	/* '&': written before every input is read */

/*
 * One operand of an asm statement.
 *
 * letter is one of r a b c d S D x m i n, or '0' to '9' for an input that
 * must share the register of that output.  expr is typed (unless the
 * front end runs syntax-only): the lvalue of a register output, the
 * FE_E_ADDR node of the lvalue of an m operand, the rvalue of a register
 * input and the typed constant expression of i and n.
 */
struct fe_asm_operand {
	char letter;
	unsigned flags;			/* FE_ASM_OPD_* */
	const char *name;		/* interned [name], or NULL */
	struct fe_expr *expr;
	uint64_t constant;		/* i, n: the value, sign- or zero-extended from its type */
	const char *reg;		/* the register a register variable fixes, or NULL */
	struct zc_loc loc;		/* the constraint string */
};

/*
 * An asm statement inside a function.
 *
 * text is the template with every %[name] written as its operand number,
 * so the later stages see only %N, %%, and a modifier letter before N.
 * The operands are the outputs in order, then the inputs in order; the
 * inputs that '+' implies are added by the translation to IR, not here.
 * clobbers holds the normalized register names ("rax" to "r15", "xmm0" to
 * "xmm15"), each once; "memory" is FE_ASM_MEMORY and "cc" is dropped.
 */
struct fe_asm {
	const char *text;		/* arena, NUL-terminated */
	unsigned flags;			/* FE_ASM_* */
	unsigned output_count;
	unsigned input_count;
	struct fe_asm_operand *operands;	/* arena: output_count + input_count */
	const char **clobbers;		/* arena: clobber_count names, each a static string */
	unsigned clobber_count;
};

/*
 * One statement node (arena).
 */
struct fe_stmt {
	enum fe_stmt_kind kind;
	struct zc_loc loc;
	struct fe_expr *expr;		/* EXPR, IF/SWITCH/WHILE/DO condition, RETURN value, FOR init expression, CASE value */
	struct fe_expr *range_last;	/* CASE: the upper bound expression of a range case LOW ... HIGH (GNU), NULL for one value */
	struct fe_expr *cond;		/* FOR condition (NULL = forever) */
	struct fe_expr *step;		/* FOR step */
	struct fe_stmt *init_decl;	/* FOR with a declaration (C99 6.8.5): an FE_S_DECL, else NULL */
	struct fe_stmt *body;		/* IF then, loops, SWITCH, LABEL/CASE/DEFAULT sub-statement */
	struct fe_stmt *else_body;
	struct fe_stmt **items;		/* COMPOUND: arena array */
	unsigned item_count;
	struct fe_local_decl *decls;	/* DECL: arena array */
	unsigned decl_count;
	struct fe_symbol *label;	/* LABEL, GOTO */
	struct fe_case *case_entry;	/* CASE, DEFAULT: points into the switch's case list */
	struct fe_switch_info *switch_info;	/* SWITCH */
	struct fe_scope_record *scope;	/* COMPOUND, FOR (C99): the symbols the block declared (for irgen slot creation) */
	int has_vla;			/* COMPOUND, FOR: a VLA is declared inside (irgen saves and restores the stack) */
	const struct fe_vla_scope *vla_scope;	/* GOTO, CASE, DEFAULT, SWITCH: the innermost variable length array in scope at the statement, NULL for none */
	const struct fe_stmt_expr_scope *stmt_expr_scope;	/* GOTO: the innermost statement expression the statement is in, NULL for none */
	struct fe_omp *omp;		/* OMP: the construct (fe_omp.h); NULL for every other kind */
	struct fe_asm *inline_asm;	/* ASM: the statement; NULL for every other kind */
	int is_attribute;		/* NULL: made of a statement attribute (fallthrough, assume), so it is a statement like any other to a statement expression that ends with it */
};

/*
 * An FE_S_OMP statement uses body, never items or else_body: body is the
 * same statement as omp->body (NULL for a stand-alone directive; for
 * sections and parallel sections an FE_S_COMPOUND of the section
 * statements, each an FE_S_OMP of kind section whose body is the block of
 * that section's statements).  So every walk that follows items, body and
 * else_body without looking at the kind (the goto and variable length
 * array checks among them) goes into the construct's statements too.
 * Only the walks that dispatch on the kind read omp.
 */

/*
 * The symbols declared by one block, in declaration order.
 */
struct fe_scope_record {
	struct fe_symbol **symbols;
	unsigned count;
};

/*
 * The spelling of the fallthrough declaration that is pending in a function,
 * which decides whether a missing label is an error or a warning.
 */
#define FE_FALLTHROUGH_STANDARD	1	/* [[fallthrough]]; */
#define FE_FALLTHROUGH_GNU	2	/* __attribute__((fallthrough)); */

/*
 * One reference of a function body to a static function (arena).
 */
struct fe_reference {
	struct fe_symbol *entity;
	struct fe_reference *next;	/* the reference before it; NULL at the first */
};

/*
 * One function being parsed, kept with its symbol until the end of the
 * translation unit.
 */
struct fe_function {
	struct fe_symbol *symbol;
	const struct fe_type *type;
	struct fe_symbol **params;	/* the parameter objects, in order */
	struct fe_expr **param_typeof_exprs;	/* same index as params: the operand of the typeof in a parameter's specifiers, evaluated on entry before that parameter's own sizes; NULL where there is none (the array itself is NULL for none at all) */
	struct fe_expr **param_dropped_lengths;	/* same index as params: the size expression of the array a parameter was declared as, which adjusting the parameter to a pointer took away; evaluated on entry after that parameter's typeof operand and before the sizes of its adjusted type; NULL where there is none (the array itself is NULL for none at all) */
	unsigned *param_entry_order;	/* the indexes of the parameters in the order their sizes and typeof operands are evaluated on entry (an old-style definition's order of declaration, each index once); NULL for the order of the indexes */
	unsigned param_count;
	struct zc_hash labels;		/* name -> struct fe_symbol * (FE_SYM_LABEL) */
	struct zc_vec addr_labels;	/* while parsing: struct fe_symbol * of every label whose address was taken, in label_ordinal order */
	struct fe_symbol **addr_label_list;	/* the labels whose address was taken, label_ordinal - 1 the index (arena), set at the end of the body */
	unsigned addr_label_count;
	struct zc_vec local_labels;	/* while parsing: struct fe_symbol * of every local label (__label__) of the blocks open, innermost last; they hide the function-wide labels of the same name */
	struct fe_stmt *body;
	struct zc_vec switch_stack;	/* struct fe_switch_info *: innermost last */
	unsigned loop_depth;		/* break/continue checks */
	unsigned breakable_depth;	/* loops + switches */
	int calls_alloca;
	int calls_returns_twice;	/* calls setjmp, _setjmp, sigsetjmp, __zed_setjmp or vfork: every local stays in memory */
	const struct fe_vla_scope *vla_scope;	/* while parsing: the innermost variable length array in scope (set by its declaration, restored at the end of its block), NULL for none */
	const struct fe_stmt_expr_scope *stmt_expr_scope;	/* while parsing: the innermost statement expression open, NULL for none */
	struct zc_vec gotos;		/* while parsing: struct fe_stmt * of every goto, in source order */
	struct fe_string *func_name;	/* C99 6.4.2.2 __func__: the name's string, made by sema on first use (arena), else NULL */
	int has_static_object;		/* C99 6.7.4p3: the body defines a modifiable object with static storage */
	struct zc_loc static_object_loc;	/* the first such definition */
	int refers_internal;		/* C99 6.7.4p3: the body refers to an identifier with internal linkage */
	struct zc_loc internal_ref_loc;	/* the first such reference */
	struct fe_reference *references;	/* the static functions the body refers to, the last reference first; NULL for none */
	int fallthrough_pending;	/* a [[fallthrough]]; (FE_FALLTHROUGH_STANDARD) or an __attribute__((fallthrough)); (FE_FALLTHROUGH_GNU) was parsed and the next block item in execution order has not been seen yet (C23 6.7.13.6p1): that item must be a case or default label of the innermost switch; 0 when none is pending */
	struct zc_loc fallthrough_loc;	/* the pending [[fallthrough]], for its diagnostic */
};

/*
 * One scalar store an initializer performs: value converted to type at offset.
 */
struct fe_init_item {
	uint64_t offset;		/* byte offset in the object */
	const struct fe_type *type;	/* scalar type of the sub-object */
	struct fe_expr *value;		/* sema'd and converted to `type` */
	unsigned bit_offset;		/* bit-field sub-object */
	unsigned bit_width;		/* 0 when not a bit-field */
	unsigned bit_unit;		/* bit-field: size in bytes of its storage unit */
	unsigned bit_avail;		/* bit-field: bytes of the unit the field may use; 0 when the whole unit may be used */
};

/*
 * A whole initializer, flattened into scalar stores.
 */
struct fe_init {
	const struct fe_type *type;	/* the object's type; an incomplete array becomes complete here */
	int is_aggregate;		/* the rest of the object is zero (6.5.7) */
	struct fe_init_item *items;	/* arena, in offset order */
	unsigned item_count;
	struct fe_string *string;	/* char/wchar_t array initialized by a string literal */
	uint64_t string_offset;		/* where the string's bytes go (for nested arrays) */
	struct zc_vec strings;		/* more (offset, string) pairs for nested char arrays: struct fe_init_string */
	struct fe_expr *pending;	/* while parsing: an initializer read ahead for a sub-aggregate without braces, not stored yet */
	struct zc_loc pending_loc;	/* where it starts */
	int pending_from_system;	/* it comes from a system header */
};

/*
 * One step of a C99 designation ([index] or .member, 6.7.8).
 */
struct fe_init_designator {
	const char *member;		/* NULL for an index */
	uint64_t index;
	struct zc_loc loc;
};

/*
 * One string literal that initializes a nested char array.
 */
struct fe_init_string {
	uint64_t offset;
	uint64_t length;		/* bytes to copy (array size, may cut the terminating zero, 6.5.7) */
	struct fe_string *string;
};


/*
 * Parses an initializer for an object of type and flattens it into scalar stores (C90 6.5.7).
 *
 * Starts at the token after '='.  A static object needs constant
 * values.  An incomplete array type is completed from the initializer.
 * Returns the initializer (arena), or NULL after a diagnostic.
 */
struct fe_init *fe_init_parse(struct fe_ctx *ctx, const struct fe_type *type, int is_static, const struct zc_loc *loc);

/*
 * Writes a static object's initial image and pointer relocations into data: 0, or -1 after a diagnostic.
 */
int fe_init_static(struct fe_ctx *ctx, const struct fe_init *init, struct ir_data *data);

/*
 * Checks the initializer of a constexpr object.
 *
 * init is the initializer fe_init_parse made for the object (its items
 * already converted to the types of the sub-objects); loc is the
 * declaration, for the diagnostics.  Every scalar the initializer sets must
 * be a constant of the kind the sub-object's type requires (a null pointer
 * for a pointer, an integer constant expression for an integer, an
 * arithmetic constant expression for a floating type, with an integer or
 * real floating value for a real floating object), and its value must be
 * represented exactly in that type: the conversion to the type does not
 * change the value (no integer out of range, no floating rounding or
 * overflow).  The characters of a string initializer must be represented
 * in the element type.  ctx, init and loc must not be NULL; init is not
 * changed.
 *
 * Returns 0 when every value passes; -1 after diagnosing each value that
 * does not ("constexpr initializer is not a constant expression",
 * "constexpr initializer changes value when converted to 'type'").
 *
 * Procedure referenced: [C23] 6.7.2p5 and p6 (constexpr initializers and
 * the exact representation), 6.6 (constant expressions).
 */
int fe_init_check_constexpr(struct fe_ctx *ctx, const struct fe_init *init, const struct zc_loc *loc);

/*
 * What kind of constant an expression evaluated to.
 */
enum fe_const_kind {
	FE_CONST_NONE,		/* not a constant expression */
	FE_CONST_INT,		/* bits, of an integral or pointer type */
	FE_CONST_FLOAT,
	FE_CONST_ADDRESS	/* symbol (object, function or string) + offset; or a null pointer when symbol == NULL */
};

/*
 * The value of a constant expression.
 */
struct fe_const {
	enum fe_const_kind kind;
	const struct fe_type *type;
	uint64_t bits;			/* INT: value wrapped to the type */
	uint64_t bits_high;		/* INT: the high 64 bits of the value extended to 128 bits by the signedness of the type; for a type of 64 bits or less, 0 or the extension of the sign of bits */
	struct zc_fp fp;		/* FLOAT: rounded to the type's format; of a complex type, the real part in the part's format */
	struct zc_fp imag;		/* FLOAT of a complex type (C99 6.2.5p13): the imaginary part in the part's format; unused otherwise */
	struct fe_symbol *symbol;	/* ADDRESS: object or function */
	struct fe_string *string;	/* ADDRESS: string literal */
	int64_t offset;			/* ADDRESS: byte offset */
};

/*
 * The kind of constant expression a place requires (C90 6.4).
 */
enum fe_const_context {
	FE_CONST_INTEGRAL,	/* integral constant expression: array size, case, enum, bit-field width, #if-free (6.4) */
	FE_CONST_ARITHMETIC,	/* arithmetic constant expression (static initializer of arithmetic type) */
	FE_CONST_INITIALIZER	/* any constant allowed in a static initializer (adds address constants) */
};


/*
 * Evaluates a typed expression as a constant of context (C90 6.4).
 *
 * Returns 1 with value filled; 0 when it is not a constant expression (no
 * diagnostic: the caller decides); -1 after diagnosing an error during the
 * evaluation (division by zero, overflow).
 */
int fe_const_eval(struct fe_ctx *ctx, const struct fe_expr *expr, enum fe_const_context context, struct fe_const *value);

/*
 * Evaluates an integral constant expression, typing it first if needed.
 *
 * Returns 1 with the value sign- or zero-extended from its type's width;
 * 0 after the error "<what> is not an integer constant expression".
 */
int fe_const_int(struct fe_ctx *ctx, struct fe_expr *expr, const char *what, uint64_t *value);

/*
 * Evaluates an integral constant expression as fe_const_int does, and keeps
 * the whole value.
 *
 * Returns 1 with *constant an integer constant of its own type, both halves
 * of a 128-bit value included, or 0 after an error has been reported.  A
 * caller that can use a value 64 bits do not hold, such as one that converts
 * it to another type, asks here.
 */
int fe_const_integer(struct fe_ctx *ctx, struct fe_expr *expr, const char *what, struct fe_const *constant);

/*
 * Evaluates the condition of an integral constant expression and tells
 * whether it is not zero, at any width.
 *
 * Returns 1 with *is_true 0 or 1; 0 after an error.
 */
int fe_const_truth(struct fe_ctx *ctx, struct fe_expr *expr, const char *what, int *is_true);

/*
 * Tells whether an integer constant is zero, in both halves: 1 or 0.
 */
int fe_const_is_zero(const struct fe_const *value);

/*
 * Tells whether a typed expression folds to a constant, as
 * __builtin_constant_p asks: an integer or floating value, a null pointer or
 * an integer cast to a pointer, or the address of a string literal; the
 * address of an object or a function is not one.  Nothing is reported, not
 * even an error found while folding (which makes the answer 0).
 *
 * Returns 1 or 0.
 */
int fe_const_probe(struct fe_ctx *ctx, const struct fe_expr *expr);

/*
 * The context of one translation: options, diagnostics, the arena of types,
 * AST and symbols, the lexer, the basic types and the scopes. Lives for one
 * fe_translate call.
 */
struct fe_ctx {
	const struct fe_options *options;
	struct zc_diag *diag;
	const struct zc_target *target;
	struct pp_state *pp;
	struct ir_module *module;
	const char *main_file;		/* interned path of the translation unit's own file, for diagnostics that skip included files; NULL when unknown */
	struct zc_arena arena;		/* types, AST, symbols: freed at the end of fe_translate */
	struct fe_lexer lexer;
	unsigned extension_depth;	/* nesting depth of __extension__ suppressing pedantic diagnostics */
	const struct fe_type *basic[FE_TY_COUNT];	/* unqualified basic types; POINTER..UNION unused */
	const struct fe_type *size_type;	/* the unsigned type of the target's size_t */
	const struct fe_type *ptrdiff_type;	/* the signed type of the target's ptrdiff_t */
	const struct fe_type *wchar_type;	/* per target (the psABI type tables) */
	const struct fe_type *va_list_type;	/* per target (the psABI va_list definitions) */
	struct fe_scope *scope;		/* innermost */
	struct fe_scope *file_scope;
	struct zc_hash entities;	/* name -> struct fe_symbol *: every identifier with linkage in the TU (6.1.2.2) */
	struct zc_vec file_symbols;	/* struct fe_symbol *: file-scope objects and functions in first-declaration order */
	struct fe_function *function;	/* the function whose body is being parsed; NULL outside a body (set back to NULL when the body ends) */
	unsigned long string_count;	/* names of string literal symbols */
	unsigned long static_count;	/* names of block-scope statics */
	struct zc_vec toplevel_asm;	/* const char *, interned texts of file-scope asm in source order */
	unsigned long extension_warned;	/* bit per E1 extension already warned under pedantic */
	unsigned long compound_literal_count;	/* names of file-scope compound literal objects (C99) */
	const struct fe_type *bitint_types[2][FE_BITINT_MAXWIDTH + 1];	/* C23: [0][N] is _BitInt(N), [1][N] unsigned _BitInt(N), made on first use by fe_type_bitint; NULL before */
	struct fe_omp *omp_innermost;	/* the innermost OpenMP construct open while its statement is parsed (the outer ones through fe_omp.parent); NULL outside every construct */
	int omp_requires_mem_order;	/* enum fe_omp_mem_order of a "requires atomic_default_mem_order" seen so far; FE_OMP_MO_NONE (0) for none */
	int omp_statement_place;	/* enum fe_omp_place: where the next fe_parse_statement stands, set by the caller just before the call and read and reset to FE_OMP_AS_SUBSTATEMENT (0) by fe_parse_statement on entry; a caller that sets nothing (if, while and the other substatements) gives 0 */
	struct fe_target pragma_target;	/* what the options pragmas carried out so far ask of the next function */
	struct fe_target_saved *target_stack;	/* what #pragma GCC push_options saved, the latest first; NULL for none */
	struct fe_visibility_saved *visibility_stack;	/* what #pragma GCC visibility push gave, the one in force first; NULL for none */
	unsigned pack_align;		/* #pragma pack(N) in force: 0 for default, else 1, 2, 4, 8 or 16 */
	struct fe_pack_saved *pack_stack;	/* what #pragma pack(push, ...) saved, the top first; NULL when empty */
	unsigned nesting;		/* the nesting levels open now (FE_NESTING_MAX at most), counted by fe_nest_enter and fe_nest_enter_at; the IR generator counts its own recursion in it, which is 0 when the parse ends */
};


/*
 * Initializes a translation context: arena, lexer, basic types, va_list type and file scope: 0, or -1 after a diagnostic.
 */
int fe_ctx_init(struct fe_ctx *ctx, const struct fe_options *options, struct pp_state *pp, struct ir_module *module, struct zc_diag *diag);

/*
 * Frees a translation context and everything in its arena.
 */
void fe_ctx_free(struct fe_ctx *ctx);

/*
 * Opens one nesting level at the current token: 0, or -1 after a diagnostic
 * when FE_NESTING_MAX levels are open (the count is not raised, and the rest
 * of the nested construct is skipped).  what names the construct.
 */
int fe_nest_enter(struct fe_ctx *ctx, const char *what);

/*
 * Opens one nesting level at loc: 0, or -1 after a diagnostic when
 * FE_NESTING_MAX levels are open.  No token is skipped.
 */
int fe_nest_enter_at(struct fe_ctx *ctx, const struct zc_loc *loc, const char *what);

/*
 * Closes the level the last successful fe_nest_enter or fe_nest_enter_at opened.
 */
void fe_nest_leave(struct fe_ctx *ctx);

/*
 * The levels of derivations and members below type (a struct or union through its record).
 */
unsigned fe_type_depth(const struct fe_type *type);

/*
 * Extension use: nothing, warning, or error per options; never diagnosed in a system header.
 */
void fe_extension(struct fe_ctx *ctx, const struct zc_loc *loc, int from_system_header, unsigned extension, const char *name);

/*
 * External declarations until EOF; 0, or -1 when errors were reported.
 */
int fe_parse_translation_unit(struct fe_ctx *ctx);

/*
 * Current token can begin declaration-specifiers.
 */
int fe_is_declaration_start(struct fe_ctx *ctx);

/*
 * Reads past the __extension__ words at the current token that stand before
 * an attribute: an __attribute__ list or an attribute specifier sequence.
 * The word marks what follows as an extension that needs no diagnostic,
 * whatever it is, so the attribute is then read as it is without the word.
 * Before anything else no token is read.  ctx must not be NULL.  Nothing is
 * diagnosed.
 */
void fe_skip_extension_before_attributes(struct fe_ctx *ctx);

/*
 * Token at distance begins a type-name (6.5.5).
 */
int fe_is_type_name_start(struct fe_ctx *ctx, unsigned distance);

/*
 * One block-scope declaration; appends struct fe_local_decl; 0 / -1.
 */
int fe_parse_block_declaration(struct fe_ctx *ctx, struct zc_vec *locals);

/*
 * 6.5.5; returns int after an error.  *typeof_expr, when not NULL, receives
 * the operand of a typeof of a variably modified type in the specifiers (or
 * NULL); NULL means the place does not evaluate the type name.
 */
const struct fe_type *fe_parse_type_name(struct fe_ctx *ctx, struct fe_expr **typeof_expr);

/*
 * 6.3.17 expression (comma).
 */
struct fe_expr *fe_parse_expression(struct fe_ctx *ctx);

/*
 * 6.3.16 assignment-expression.
 */
struct fe_expr *fe_parse_assignment(struct fe_ctx *ctx);

/*
 * 6.4 constant-expression syntax.
 */
struct fe_expr *fe_parse_conditional(struct fe_ctx *ctx);

/*
 * Returns a new zero-filled expression node (arena).
 */
struct fe_expr *fe_expr_new(struct fe_ctx *ctx, enum fe_expr_kind kind, const struct zc_loc *loc);

/*
 * S-expression for tests and -dump.
 */
void fe_expr_dump(const struct fe_expr *expr, struct zc_buf *out);

/*
 * 6.6.
 */
struct fe_stmt *fe_parse_statement(struct fe_ctx *ctx);

/*
 * Parses an asm statement from its keyword (fe_asm.c); the token at the
 * lexer is the keyword.
 *
 * Reads the qualifiers, the template, the operand and clobber lists and
 * the closing semicolon, checks them (unless syntax-only, where only the
 * spelling is checked) and returns an FE_S_ASM statement.  After an error
 * the rest of the statement is skipped and an FE_S_NULL statement is
 * returned.  Never NULL.
 */
struct fe_stmt *fe_parse_asm_statement(struct fe_ctx *ctx);

/*
 * Writes an asm statement in the S-expression form of fe_stmt_dump
 * (fe_asm.c).
 */
void fe_asm_dump(const struct fe_asm *inline_asm, struct zc_buf *out);

/*
 * 6.6.2; open_scope 0 for a function body (the prototype scope is used).
 */
struct fe_stmt *fe_parse_compound(struct fe_ctx *ctx, int open_scope);

/*
 * Reads block items in a scope of their own until the current token is
 * '}' or EOF or carries an unclaimed "omp section" pragma, and returns
 * them as an FE_S_COMPOUND (the '}' is not consumed).  loc is the place
 * of the returned statement.  Never NULL; an empty sequence gives a
 * compound of 0 items.  Used with openmp only.
 *
 * Procedure referenced: [OMP52] 11.3 (sections: each section is a
 * structured block sequence) and the glossary's structured block sequence.
 */
struct fe_stmt *fe_parse_block_sequence(struct fe_ctx *ctx, const struct zc_loc *loc);

/*
 * Body, labels check; 0 / -1.
 */
int fe_parse_function_body(struct fe_ctx *ctx, struct fe_function *function);

/*
 * Returns a new zero-filled statement node (arena).
 */
struct fe_stmt *fe_stmt_new(struct fe_ctx *ctx, enum fe_stmt_kind kind, const struct zc_loc *loc);

/*
 * S-expression for tests.
 */
void fe_stmt_dump(const struct fe_stmt *stmt, struct zc_buf *out);

/*
 * Types a whole tree; calls options->test_hook.
 */
struct fe_expr *fe_sema_full_expr(struct fe_ctx *ctx, struct fe_expr *expr);

/*
 * Types one node after its operands.
 */
struct fe_expr *fe_sema_expr(struct fe_ctx *ctx, struct fe_expr *expr);

/*
 * Lvalue conversion, array/function decay (6.2.2.1).
 */
struct fe_expr *fe_sema_rvalue(struct fe_ctx *ctx, struct fe_expr *expr);

/*
 * CONVERT node when the unqualified types differ.
 */
struct fe_expr *fe_sema_convert(struct fe_ctx *ctx, struct fe_expr *expr, const struct fe_type *type);

/*
 * 6.3.16.1 constraints.
 */
struct fe_expr *fe_sema_assign_convert(struct fe_ctx *ctx, struct fe_expr *expr, const struct fe_type *type, const char *context);

/*
 * Scalar controlling expression (6.6.4.1, 6.6.5).
 */
struct fe_expr *fe_sema_condition(struct fe_ctx *ctx, struct fe_expr *expr);

/*
 * Warns when an expression statement discards the result of a nodiscard
 * call.
 *
 * expr is the typed full expression of an expression statement (after
 * fe_sema_full_expr); it may be NULL after an error, and then nothing is
 * done.  The value is discarded, so a call of a function declared
 * [[nodiscard]], or of a function whose return type is a structure, union
 * or enumeration whose tag was declared [[nodiscard]], warns "ignoring
 * return value of 'f' declared with attribute nodiscard" (with ": message"
 * when the attribute had one), unless the outermost operator is a cast to
 * void.  The left operand of a comma operator is discarded too and is
 * checked the same way; the right operand is the statement's value; the
 * arms of a conditional operator are not checked.  ctx must not be NULL.
 * There is no error.
 *
 * Procedure referenced: [C23] 6.7.13.3p4 (a nodiscard call evaluated as a
 * void expression), 6.5.18 (the comma operator), 6.8.4 (expression
 * statements).
 */
void fe_sema_check_discard(struct fe_ctx *ctx, const struct fe_expr *expr);

/*
 * 6.2.2.3.
 */
int fe_is_null_pointer_constant(struct fe_ctx *ctx, const struct fe_expr *expr);

/*
 * 6.2.2.1.
 */
int fe_is_modifiable_lvalue(const struct fe_expr *expr);

/*
 * An int 0 node to continue after an error.
 */
struct fe_expr *fe_sema_error(struct fe_ctx *ctx, const struct zc_loc *loc);

/*
 * Zero or more __attribute__((...)); 0 / -1.
 */
int fe_builtin_parse_attributes(struct fe_ctx *ctx, struct fe_attrs *attrs);

/*
 * Adds the words of a target that comes after those of into.
 */
void fe_builtin_target_append(struct fe_target *into, const struct fe_target *from);

/*
 * Reports a target attribute or an options pragma that takes the
 * floating-point registers from function, when the unit does not keep out of
 * them, and then clears what target asked for: only the words taken back
 * stay.
 */
void fe_builtin_refuse_target(struct fe_ctx *ctx, struct fe_target *target, const struct fe_symbol *function);

/*
 * Carries out the options pragmas passed so far.
 *
 * The state after them is ctx->pragma_target.
 */
void fe_builtin_carry_out_options(struct fe_ctx *ctx);

/*
 * Reads the arguments of a GNU attribute whose name was read and adds it to attrs: 1, or 0 when it has no effect.
 *
 * shown is the name the diagnostics give the attribute (prefix::name in the
 * standard syntax); NULL gives the name as spelling has it.
 */
int fe_builtin_parse_named_attribute(struct fe_ctx *ctx, const struct zc_loc *loc, const char *spelling, size_t length, const char *shown, struct fe_attrs *attrs);

/*
 * Applies packed and aligned attributes to a tag.
 */
void fe_builtin_apply_record_attrs(struct fe_ctx *ctx, struct fe_record *record, const struct fe_attrs *attrs);

/*
 * Applies weak, visibility, section, used, noinline, always_inline, aligned and noreturn attributes to a symbol.
 */
void fe_builtin_apply_symbol_attrs(struct fe_ctx *ctx, struct fe_symbol *symbol, const struct fe_attrs *attrs);

/*
 * Judges section, weak, alias, packed, constructor, destructor and
 * returns_twice by what they were written on: one the place does not take
 * is reported and taken out of attrs.
 *
 * name is the name declared there; from_system keeps the warnings of a
 * system header quiet.
 */
void fe_builtin_check_place(struct fe_ctx *ctx, const struct zc_loc *loc, struct fe_attrs *attrs, enum fe_entity_place place, const char *name, int from_system);

/*
 * Decides what persistent asks of one declaration of an object of static
 * storage, after fe_builtin_check_place: placing it in .persistent, or nothing
 * with a warning.
 *
 * earlier holds the attributes of the name's earlier declarations, or NULL.
 * A section attribute and persistent exclude each other; the one written
 * first wins.
 */
void fe_builtin_resolve_persistent(struct fe_ctx *ctx, const struct zc_loc *loc, struct fe_attrs *attrs, const struct fe_attrs *earlier, int has_initializer, int is_const, int is_thread_local, const char *name, int from_system);

/*
 * FE_BUILTIN_NONE for an ordinary name.
 */
enum fe_builtin fe_builtin_lookup(struct fe_ctx *ctx, const char *name);

/*
 * The name of the index-th builtin of the table, or NULL past the last one.
 */
const char *fe_builtin_table_name(size_t index);

/*
 * The base name (without __builtin_ and without an f or l suffix) of the
 * index-th function of <math.h> that a builtin calls, or NULL past the last one.
 */
const char *fe_builtin_libm_name(size_t index);

/*
 * The name after __sync_ of the index-th operation of the __sync_ family, or
 * NULL past the last one.
 */
const char *fe_builtin_sync_name(size_t index);

/*
 * The name of the index-th attribute of the table that __attribute__ reads,
 * or NULL past the last one; *supported is 0 for an attribute that is, or may
 * be, an error to use.
 */
const char *fe_builtin_attribute_name(size_t index, int *supported);

/*
 * Tells whether prefix::name, with a prefix other than gnu, is an attribute
 * that changes the program on the target and that the compiler does not carry
 * out, so it has to be an error: 1 or 0.
 */
int fe_builtin_prefixed_attribute_unsupported(struct fe_ctx *ctx, const char *prefix, const char *name);

/*
 * Checks whether an unsupported attribute's argument clause is a harmless no-op.
 * Returns 1 when accepted (clause consumed), -1 when not harmless (clause consumed),
 * or 0 when no clause was consumed.
 */
int fe_builtin_attribute_is_harmless_noop(struct fe_ctx *ctx, const char *name);

/*
 * Types a FE_E_BUILTIN_CALL.
 */
struct fe_expr *fe_builtin_sema(struct fe_ctx *ctx, struct fe_expr *call);

/*
 * IR for a typed FE_E_BUILTIN_CALL.
 */
int fe_builtin_irgen(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);

/*
 * The attributes of C23 6.7.13 that the front end tells apart: the standard
 * attributes, an unknown attribute without a prefix (a constraint violation
 * of 6.7.13.2p2, diagnosed with a warning and ignored), and an attribute
 * with a prefix (ignored without a diagnostic, 6.7.13.1p2, except gnu::name,
 * which is read as __attribute__((name)), and the names of
 * fe_builtin_prefixed_attribute_unsupported, which are errors).
 */
enum fe_std_attr {
	FE_ATTR_DEPRECATED,		/* deprecated, __deprecated__ (6.7.13.5) */
	FE_ATTR_FALLTHROUGH,		/* fallthrough, __fallthrough__ (6.7.13.6) */
	FE_ATTR_MAYBE_UNUSED,		/* maybe_unused, __maybe_unused__ (6.7.13.4) */
	FE_ATTR_NODISCARD,		/* nodiscard, __nodiscard__ (6.7.13.3) */
	FE_ATTR_NORETURN,		/* noreturn, __noreturn__, _Noreturn, ___Noreturn__ (6.7.13.7) */
	FE_ATTR_UNSEQUENCED,		/* unsequenced, __unsequenced__ (6.7.13.8.3) */
	FE_ATTR_REPRODUCIBLE,		/* reproducible, __reproducible__ (6.7.13.8.2) */
	FE_ATTR_UNKNOWN,		/* any other identifier without a prefix */
	FE_ATTR_PREFIXED,		/* prefix :: identifier, ignored */
	FE_ATTR_GNU			/* gnu::name or __gnu__::name that has an effect: read as __attribute__((name)) into gnu */
};

/*
 * One attribute of an attribute specifier sequence, as fe_attr_parse_sequence
 * read it.  Lives in the context's arena until the end of the translation
 * unit.
 */
struct fe_attr {
	enum fe_std_attr kind;
	struct zc_loc loc;		/* the attribute token */
	const char *name;		/* interned spelling of the attribute token, "prefix::name" for FE_ATTR_PREFIXED */
	const char *message;		/* deprecated and nodiscard: the string of the argument clause, interned without quotes; NULL without a clause */
	int is_noreturn_keyword;	/* FE_ATTR_NORETURN spelled _Noreturn or ___Noreturn__ (obsolescent, 6.7.13.7p2) */
	struct fe_attrs *gnu;		/* FE_ATTR_GNU: what the attribute asks for (arena) */
};

/*
 * Adds the attributes of from to into: flags add up, the larger alignment wins, the later section replaces the earlier, and the first visibility is kept (one that differs marks visibility_conflict).
 */
void fe_decl_merge_attrs(struct fe_attrs *into, const struct fe_attrs *from);

/*
 * The attributes of one attribute specifier sequence: every [[ ]] in a row,
 * in source order (6.7.13.2p1).  Filled by fe_attr_parse_sequence; the array
 * lives in the context's arena.  count 0 means no attribute (an empty
 * sequence, or [[ ]] that held none).
 */
struct fe_attr_seq {
	unsigned count;
	struct fe_attr *attrs;		/* arena; NULL when count is 0 */
	struct zc_loc loc;		/* the first [[ */
};

/*
 * Where an attribute specifier sequence stands, which decides what it
 * appertains to (6.7.13.1p3) and so which attributes are allowed there.
 */
enum fe_attr_place {
	FE_AP_DECLARATION,	/* [[...]] at the start of a declaration: each declared entity */
	FE_AP_DECLARATOR,	/* after the identifier of a declarator: that entity */
	FE_AP_DECLSPEC,		/* after the declaration specifiers: the type (ignored after checking) */
	FE_AP_POINTER,		/* after * in a pointer declarator: the pointer type */
	FE_AP_ARRAY,		/* after ] of an array declarator: the array type */
	FE_AP_FUNCTION_TYPE,	/* after ) of a function declarator: the function type */
	FE_AP_TAG,		/* after struct/union/enum: the tag */
	FE_AP_ENUMERATOR,	/* after an enumeration constant */
	FE_AP_MEMBER,		/* start of a member declaration */
	FE_AP_PARAMETER,	/* start of a parameter declaration */
	FE_AP_STATEMENT,	/* start of a statement (not a declaration) */
	FE_AP_ATTRIBUTE_DECLARATION,	/* [[...]] ; */
	FE_AP_LABEL		/* start of a label */
};

/*
 * Tells whether an attribute specifier sequence starts at the current token.
 *
 * Returns 1 when the current token and the next one are both [ (two
 * FE_P_LBRACKET tokens, adjacent or not), and 0 otherwise.  The answer is
 * the same in every edition: before C23 the two brackets are a mistake at
 * each place that asks, so reading them is an extension that changes no
 * correct program.  ctx must not be NULL.  No token is consumed and nothing
 * is diagnosed.
 *
 * Procedure referenced: [C23] 6.7.13.2p1 (attribute-specifier: [ [
 * attribute-list ] ]).
 */
int fe_attr_at_start(struct fe_ctx *ctx);

/*
 * Reads zero or more attribute specifiers [[ attribute-list ]] in a row.
 *
 * Reads while fe_attr_at_start is 1, so a sequence of zero specifiers reads
 * nothing.  Before C23 a sequence is reported as an extension when -pedantic
 * asks.  An attribute list may hold empty attributes and repeated
 * commas.  An attribute token is an identifier or "prefix :: identifier"
 * (a keyword is read as an identifier there, 6.7.13.2p3), and its argument
 * clause is a balanced token sequence of (), [] and {} pairs.  The seven
 * standard attributes, also spelled __name__, get their kind; another name
 * without a prefix is FE_ATTR_UNKNOWN and warns "unknown attribute 'name'
 * ignored" once for that attribute (whatever -Wall says).  gnu::name and
 * __gnu__::name are read as __attribute__((name)) into FE_ATTR_GNU, except
 * that gnu::fallthrough is the standard attribute and a name that has no
 * effect is FE_ATTR_PREFIXED; another prefixed one is
 * FE_ATTR_PREFIXED and is not diagnosed, unless
 * fe_builtin_prefixed_attribute_unsupported makes it an error.  The
 * argument clause of deprecated and nodiscard must be ( string-literal )
 * and is kept in message; any
 * other clause of theirs is an error, and so is any clause of fallthrough,
 * maybe_unused, noreturn, unsequenced and reproducible.  ctx and seq must
 * not be NULL; seq is overwritten.
 *
 * Returns 0 with seq filled (count 0 when there was no attribute); -1
 * after a diagnostic for a list that does not end in ]], an unbalanced
 * argument clause, a bad argument clause or the end of the file, with
 * the attributes read before the error in seq.  The tokens are source text
 * (untrusted): reading stops at the end of the file, so it always ends.
 *
 * Procedure referenced: [C23] 6.7.13.2 (syntax, constraint p2, p3), the
 * constraints of 6.7.13.3 to 6.7.13.8 (the argument clause each standard
 * attribute takes), 6.7.13.1p4 (the __name__ spelling).
 */
int fe_attr_parse_sequence(struct fe_ctx *ctx, struct fe_attr_seq *seq);

/*
 * Checks that each attribute of seq may appertain to what stands at place,
 * and records its effect in attrs.
 *
 * deprecated sets deprecated and deprecated_message; nodiscard sets
 * nodiscard and nodiscard_message; maybe_unused sets maybe_unused;
 * noreturn and _Noreturn set noreturn and std_noreturn; fallthrough,
 * unsequenced, reproducible, unknown and prefixed attributes record
 * nothing.  An attribute that may not appertain to place (for example
 * nodiscard on an object, fallthrough anywhere but an attribute
 * declaration, unsequenced on anything but a function type) is the error
 * "'name' attribute cannot be applied here".  The places each attribute
 * allows are those of the standard's subclause for it; a place that
 * depends on what is declared (a function or an object) is checked by the
 * caller, which passes the place of what it declares.  ctx and seq must
 * not be NULL; attrs may be NULL for a place that records nothing
 * (FE_AP_DECLSPEC, FE_AP_POINTER, FE_AP_ARRAY, FE_AP_FUNCTION_TYPE,
 * FE_AP_STATEMENT, FE_AP_ATTRIBUTE_DECLARATION).  Attributes already in
 * attrs stay (a later declaration adds to an earlier one).
 *
 * Returns 0, or -1 after at least one such error (the attributes that may
 * appertain are still recorded).
 *
 * Procedure referenced: [C23] 6.7.13.1p3 (appertaining attributes), the
 * constraints of 6.7.13.3 to 6.7.13.8 (what each attribute may appertain
 * to).
 */
int fe_attr_apply(struct fe_ctx *ctx, const struct fe_attr_seq *seq, enum fe_attr_place place, struct fe_attrs *attrs);

/*
 * Warns about the use of a deprecated name.
 *
 * Called for every use of a name: an identifier in an expression, a
 * typedef name, a tag, a member access and an enumeration constant.  When
 * attrs is not NULL and attrs->deprecated is set, warns "'name' is
 * deprecated" at loc, followed by ": message" when the attribute had one;
 * otherwise does nothing.  name is the name as written (NUL-terminated);
 * ctx, name and loc must not be NULL.  There is no error.
 *
 * Procedure referenced: [C23] 6.7.13.5 (deprecated, recommended practice
 * p6).
 */
void fe_attr_note_use(struct fe_ctx *ctx, const struct fe_attrs *attrs, const char *name, const struct zc_loc *loc);

/*
 * One block-scope declaration after an attribute specifier sequence the
 * caller has read already; appends struct fe_local_decl; 0 / -1.
 *
 * leading is the sequence at the start of the declaration (C23 6.7.13.2p1),
 * or NULL, and then the sequence is read here.  A sequence of attributes
 * followed by a semicolon is an attribute declaration.
 *
 * gnu is what the __attribute__ lists the caller read at the start of the
 * declaration ask for, or NULL; it adds up with the lists among the
 * specifiers.
 */
int fe_parse_block_declaration_after_attrs(struct fe_ctx *ctx, struct zc_vec *locals, const struct fe_attr_seq *leading, const struct fe_attrs *gnu);

/*
 * An expression's result while generating IR.
 */
enum fe_value_kind {
	FE_VALUE_NONE,		/* void */
	FE_VALUE_SCALAR,	/* operand holds the value; type is its IR type */
	FE_VALUE_ADDRESS,	/* an lvalue or an aggregate: operand is the address (the target's pointer type), plus offset */
	FE_VALUE_BITFIELD	/* address of the storage unit, plus bit position */
};

/*
 * One expression's result while generating IR.
 */
struct fe_value {
	enum fe_value_kind kind;
	struct ir_operand operand;
	enum ir_type type;		/* SCALAR: value type; ADDRESS: type of the object (IR_BLK for aggregates); BITFIELD: unit type */
	int64_t offset;			/* ADDRESS, BITFIELD: added to the address */
	unsigned bit_offset;		/* BITFIELD */
	unsigned bit_width;		/* BITFIELD */
	int bit_signed;			/* BITFIELD: sign-extend on read */
	int is_volatile;
	unsigned align;			/* ADDRESS: known alignment of the object */
	unsigned pointee_align;		/* SCALAR pointer: known alignment of what it points to when it is lower than its type says (an array decayed from a packed member); 0 when only the type is known */
	enum ir_type bit_type;		/* BITFIELD: type of the value, which is wider than the unit type when the unit is cut down to the bytes the field covers */
	unsigned bit_avail;		/* BITFIELD: bytes of the unit the field may use, read and written in pieces; 0 when the whole unit may be used */
};

/*
 * The state of the function being generated.
 */
struct fe_irgen {
	struct fe_ctx *ctx;
	struct ir_module *module;
	struct ir_func *func;
	struct fe_function *function;
	struct ir_builder builder;	/* builder.block is the current block; NULL after a terminator */
	uint32_t block_scope;		/* the scope of the innermost block, which its objects live in; builder.scope is it or a scope inside it */
	struct zc_vec break_blocks;	/* struct ir_block *, innermost last */
	struct zc_vec continue_blocks;	/* struct ir_block *, innermost last */
	struct fe_switch_info *current_switch;
	struct zc_vec vla_saves;	/* ir_vreg: the stack position saved before each variable length array in scope, outermost first */
	struct zc_vec break_vla_depths;	/* unsigned: vla_saves.count when each break scope (loop or switch) began, parallel to break_blocks */
	struct zc_vec continue_vla_depths;	/* unsigned: vla_saves.count when each loop began, parallel to continue_blocks */
	struct zc_vec goto_dispatches;	/* struct fe_goto_dispatch (fe_irgen.c): the blocks the goto * statements jump through, one for each set of variable length arrays in scope */
	struct fe_omp_gen *omp;		/* the OpenMP translation's state (its regions and loops), private to fe_omp_irgen.c; NULL until it is first needed */
};

/*
 * Module symbol index of an object/function entity (creates it).
 */
uint32_t fe_irgen_symbol(struct fe_ctx *ctx, struct fe_symbol *symbol);

/*
 * Module symbol of a string literal (".str.N", internal).
 */
uint32_t fe_irgen_string(struct fe_ctx *ctx, struct fe_string *string);

/*
 * Defines a static-storage object's data.
 */
int fe_irgen_object(struct fe_ctx *ctx, struct fe_symbol *symbol, const struct fe_init *init);

/*
 * Whole function; 0 / -1.
 */
int fe_irgen_function(struct fe_ctx *ctx, struct fe_symbol *symbol, struct fe_function *function);

/*
 * Value as written (lvalue stays ADDRESS).
 */
int fe_irgen_expr(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);

/*
 * Loads lvalues: SCALAR, or ADDRESS for aggregates.
 */
int fe_irgen_rvalue(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);

/*
 * Emits a floating constant of a floating type and returns its register.
 */
struct ir_operand fe_irgen_float_constant(struct fe_irgen *gen, const struct fe_type *type, const struct zc_fp *value);

/*
 * Brings a scalar to the canonical form of a bit-precise type, whose bits
 * outside its width are the sign or zeros; a value of any other type is
 * returned as it is.
 */
struct ir_operand fe_irgen_bitint_canonical(struct fe_irgen *gen, struct ir_operand operand, const struct fe_type *type);

/*
 * Branches on a scalar.
 */
int fe_irgen_condition(struct fe_irgen *gen, const struct fe_expr *expr, struct ir_block *true_block, struct ir_block *false_block);

/*
 * Generates the IR of one statement: 0, or -1 after a diagnostic.
 */
int fe_irgen_stmt(struct fe_irgen *gen, const struct fe_stmt *stmt);


#endif
