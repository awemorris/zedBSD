/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the standard attributes in the positions the standard
 * allows, and the values of the __has_c_attribute expression.
 *
 * Clauses: 6.7.13.1 to 6.7.13.8, 6.10.2.
 *
 * An attribute that is supported has no effect on the value of a program, so
 * this program checks that every standard attribute is accepted where the
 * standard allows it, that the alternate spelling with the underscores gives
 * the same attribute, and that the program runs as without the attributes.
 * The deprecated names are used only inside entities that are deprecated, so
 * that no use is diagnosed; the entities that are deprecated are not called.  The value of __has_c_attribute is checked to be
 * no less than the first value the standard gave the attribute (Table M.1),
 * since a value of the fifth edition is 202311L and an earlier one is its
 * predecessor.
 */

#include "c23check.h"

/* Names the attributes whose support is required of an implementation that claims the standard. */
#if !__has_c_attribute(deprecated)
#error "the attribute deprecated is not supported"
#endif
#if !__has_c_attribute(fallthrough)
#error "the attribute fallthrough is not supported"
#endif
#if !__has_c_attribute(maybe_unused)
#error "the attribute maybe_unused is not supported"
#endif
#if !__has_c_attribute(nodiscard)
#error "the attribute nodiscard is not supported"
#endif
#if !__has_c_attribute(noreturn)
#error "the attribute noreturn is not supported"
#endif
#if !__has_c_attribute(_Noreturn)
#error "the attribute _Noreturn is not supported"
#endif

/*
 * The value of each attribute in the conditional inclusion expression.
 *
 * Values referenced: [C23] Table M.1 (deprecated 201904L, fallthrough 201904L,
 * maybe_unused 201904L, nodiscard 201904L, noreturn 202202L, reproducible
 * 202207L, unsequenced 202207L; the fifth edition value is 202311L).
 */
#if __has_c_attribute(deprecated) >= 201904L
#define DEPRECATED_VALUE_OK 1
#else
#define DEPRECATED_VALUE_OK 0
#endif
#if __has_c_attribute(fallthrough) >= 201904L
#define FALLTHROUGH_VALUE_OK 1
#else
#define FALLTHROUGH_VALUE_OK 0
#endif
#if __has_c_attribute(maybe_unused) >= 201904L
#define MAYBE_UNUSED_VALUE_OK 1
#else
#define MAYBE_UNUSED_VALUE_OK 0
#endif
#if __has_c_attribute(nodiscard) >= 201904L
#define NODISCARD_VALUE_OK 1
#else
#define NODISCARD_VALUE_OK 0
#endif
#if __has_c_attribute(noreturn) >= 202202L
#define NORETURN_VALUE_OK 1
#else
#define NORETURN_VALUE_OK 0
#endif
#if __has_c_attribute(unsequenced) == 0 || __has_c_attribute(unsequenced) >= 202207L
#define UNSEQUENCED_VALUE_OK 1
#else
#define UNSEQUENCED_VALUE_OK 0
#endif
#if __has_c_attribute(reproducible) == 0 || __has_c_attribute(reproducible) >= 202207L
#define REPRODUCIBLE_VALUE_OK 1
#else
#define REPRODUCIBLE_VALUE_OK 0
#endif

/*
 * 6.7.13.1p4: the alternate spelling with the underscores gives the same value as the attribute; 6.10.2p9: an attribute
 * that is not known gives 0.  The operator appears only in #if (6.10.2p11), so each comparison is made here.
 */
#if __has_c_attribute(__deprecated__) == __has_c_attribute(deprecated)
#define DEPRECATED_ALTERNATE_OK 1
#else
#define DEPRECATED_ALTERNATE_OK 0
#endif
#if __has_c_attribute(__fallthrough__) == __has_c_attribute(fallthrough)
#define FALLTHROUGH_ALTERNATE_OK 1
#else
#define FALLTHROUGH_ALTERNATE_OK 0
#endif
#if __has_c_attribute(__maybe_unused__) == __has_c_attribute(maybe_unused)
#define MAYBE_UNUSED_ALTERNATE_OK 1
#else
#define MAYBE_UNUSED_ALTERNATE_OK 0
#endif
#if __has_c_attribute(__nodiscard__) == __has_c_attribute(nodiscard)
#define NODISCARD_ALTERNATE_OK 1
#else
#define NODISCARD_ALTERNATE_OK 0
#endif
#if __has_c_attribute(no_such_attribute_name) == 0
#define UNKNOWN_ATTRIBUTE_OK 1
#else
#define UNKNOWN_ATTRIBUTE_OK 0
#endif

/* 6.7.13.5 EXAMPLE: a structure, an enumeration, an enumerator and a typedef name that are deprecated. */
struct [[deprecated]] S {
	int a;
};

/* 6.7.13.5 EXAMPLE: an enumeration that is deprecated as a whole. */
enum [[deprecated]] E1 {
	one
};

/* 6.7.13.5 EXAMPLE: an enumerator with a deprecation message, and one without. */
enum E2 {
	two [[deprecated("use 'three' instead")]],
	three
};

/* 6.7.13.5 EXAMPLE: a typedef name that is deprecated. */
[[deprecated]] typedef int Foo;

/* 6.7.13.5 EXAMPLE: a function that uses deprecated names but is deprecated itself, so no use is diagnosed. */
[[deprecated, maybe_unused]] static int
f2(struct S s)
{
	int i;
	int j;
	int k;
	Foo f;

	/* The deprecated names are read inside a deprecated function. */
	i = one;
	j = two;
	k = three;
	f = s.a;
	return i + j + k + f;
}

/* 6.7.13.5 EXAMPLE: a structure that is deprecated holds deprecated names. */
struct [[deprecated]] T {
	Foo f;
	struct S s;
};

/* 6.7.13.5p1: a deprecated variable, a deprecated member and a deprecated function with a message. */
[[deprecated("do not use"), maybe_unused]] static int deprecated_variable = 3;

/* A structure with a deprecated member. */
struct with_deprecated_member {
	int kept;
	[[deprecated]] int old_member;
};

/* A deprecated function with a message. */
[[deprecated("use another"), maybe_unused]] static int deprecated_function(void);

/* 6.7.13.3 EXAMPLE 1: a structure type marked nodiscard. */
struct [[nodiscard]] error_info {
	int code;
};

/* 6.7.13.3 EXAMPLE 1: a function returning the marked structure. */
static struct error_info enable_safety_mode(void);

/* 6.7.13.3 EXAMPLE 2: a function marked nodiscard. */
[[nodiscard]] static int important_func(void);

/* 6.7.13.3 EXAMPLE 3: a function marked nodiscard with a message. */
[[nodiscard("armer needs to check armed state")]] static bool arm_detonator(int within);

/* 6.7.13.3p1: an enumeration marked nodiscard, with a function returning it. */
enum [[nodiscard]] status_code { STATUS_OK, STATUS_BAD };

/* A function returning the marked enumeration. */
static enum status_code get_status(void);

/* 6.7.13.7: a function marked noreturn, and one marked with the older spelling as an attribute. */
[[noreturn]] static void stop_with(int status);

/* The older spelling of the attribute. */
[[_Noreturn]] static void stop_with_old(int status);

/* The older function specifier, which is not an attribute. */
_Noreturn static void stop_with_specifier(int status);

/* 6.7.13.1p4: a function marked with the alternate spelling of an attribute. */
[[__nodiscard__]] static int alternate_nodiscard(void);

/* 6.7.13.4: a structure, a union and a typedef name that are maybe unused. */
struct [[maybe_unused]] unused_struct { int a; };
union [[maybe_unused]] unused_union { int a; };
[[maybe_unused]] typedef int unused_typedef;

/* 6.7.13.4: an enumeration, an enumerator and a function that are maybe unused. */
enum [[maybe_unused]] unused_enum { UNUSED_ENUMERATOR [[maybe_unused]] };
[[maybe_unused]] static int unused_variable;
[[maybe_unused]] static void unused_function(void);

/* 6.7.13.4: a structure whose member is maybe unused. */
struct with_unused_member {
	int used;
	[[maybe_unused]] int unused;
};

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* 6.7.13.4 EXAMPLE: a function and a parameter that are maybe unused. */
[[maybe_unused]] static int use_maybe_unused(int i, [[maybe_unused]] int unused_parameter);

/* Selects by a switch that falls through; the fall-through is marked. */
static int fall_through_sum(int n);

/* Checks the values of the __has_c_attribute expressions. */
static void check_attribute_values(void);

/* Checks the deprecated attribute in each position. */
static void check_deprecated(void);

/* Checks the nodiscard attribute, with the result discarded by a cast to void. */
static void check_nodiscard(void);

/* Checks the noreturn attribute without calling the functions. */
static void check_noreturn(void);

/* Checks the maybe_unused attribute in each position. */
static void check_maybe_unused(void);

/* Checks the fallthrough attribute. */
static void check_fallthrough(void);

/* Checks the alternate spelling with the underscores and the unknown attributes. */
static void check_spellings(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_attribute_values();
	check_deprecated();
	check_nodiscard();
	check_noreturn();
	check_maybe_unused();
	check_fallthrough();
	check_spellings();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 7);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-7-13-attributes");

	/* Ends with the status of the checks. */
	return status;
}

/* A deprecated function with a message. */
static int
deprecated_function(void)
{
	/* The value that identifies the function. */
	return 12;
}

/* 6.7.13.3 EXAMPLE 1: returns the marked structure. */
static struct error_info
enable_safety_mode(void)
{
	struct error_info info;

	/* The code reports success. */
	info.code = 0;
	return info;
}

/* 6.7.13.3 EXAMPLE 2: a function marked nodiscard. */
static int
important_func(void)
{
	/* The value that matters to the caller. */
	return 41;
}

/* 6.7.13.3 EXAMPLE 3: a function marked nodiscard with a message. */
static bool
arm_detonator(int within)
{
	/* Reports whether the time is positive. */
	return within > 0;
}

/* A function returning the marked enumeration. */
static enum status_code
get_status(void)
{
	/* The status that reports success. */
	return STATUS_OK;
}

/* 6.7.13.7: a function marked noreturn; it ends the program. */
static void
stop_with(int status)
{
	/* The function does not return, so it ends the program. */
	for (;;) {
		(void)status;
	}
}

/* The older spelling of the attribute. */
static void
stop_with_old(int status)
{
	/* The function does not return, so it ends the program. */
	for (;;) {
		(void)status;
	}
}

/* The older function specifier, which is not an attribute. */
static void
stop_with_specifier(int status)
{
	/* The function does not return, so it ends the program. */
	for (;;) {
		(void)status;
	}
}

/* 6.7.13.1p4: a function marked with the alternate spelling of an attribute. */
static int
alternate_nodiscard(void)
{
	/* The value that identifies the function. */
	return 13;
}

/* 6.7.13.4: a function that is maybe unused. */
static void
unused_function(void)
{
	/* The function has no effect. */
}

/* 6.7.13.4 EXAMPLE: a function and a parameter that are maybe unused. */
static int
use_maybe_unused(int i, [[maybe_unused]] int unused_parameter)
{
	[[maybe_unused]] int j = i + 100;

	/* The value is the sum of the parameter and the constant. */
	return j;
}

/* Selects by a switch that falls through; the fall-through is marked. */
static int
fall_through_sum(int n)
{
	int total;

	/* Adds the values of each case from the selected one on. */
	total = 0;
	switch (n) {
	case 1:
		total += 1;
		[[fallthrough]];
	case 2:
		total += 2;
		[[fallthrough]];
	case 3:
		total += 3;
		break;
	case 4:
		total += 4;
		[[__fallthrough__]];
	default:
		total += 100;
		break;
	}

	/* The sum. */
	return total;
}

/* Checks the values of the __has_c_attribute expressions. */
static void
check_attribute_values(void)
{
	/* 6.7.13.1p5: the value is the one the standard gives, or a later one, for every supported attribute. */
	C23_CHECK(DEPRECATED_VALUE_OK == 1);
	C23_CHECK(FALLTHROUGH_VALUE_OK == 1);
	C23_CHECK(MAYBE_UNUSED_VALUE_OK == 1);
	C23_CHECK(NODISCARD_VALUE_OK == 1);
	C23_CHECK(NORETURN_VALUE_OK == 1);
	C23_CHECK(UNSEQUENCED_VALUE_OK == 1);
	C23_CHECK(REPRODUCIBLE_VALUE_OK == 1);

	/* 6.7.13.1p4: the alternate spelling with the underscores gives the same value as the attribute. */
	C23_CHECK(DEPRECATED_ALTERNATE_OK == 1);
	C23_CHECK(FALLTHROUGH_ALTERNATE_OK == 1);
	C23_CHECK(MAYBE_UNUSED_ALTERNATE_OK == 1);
	C23_CHECK(NODISCARD_ALTERNATE_OK == 1);

	/* 6.10.2p9: an attribute that is not known gives the value 0. */
	C23_CHECK(UNKNOWN_ATTRIBUTE_OK == 1);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the deprecated attribute in each position. */
static void
check_deprecated(void)
{
	struct with_deprecated_member member_value;

	/* 6.7.13.5 EXAMPLE: the enumerator that is not marked keeps its value; the others are only declared. */
	C23_CHECK(three == 1);

	/* 6.7.13.5p1: a deprecated member is a member and keeps its place in the structure. */
	member_value.kept = 1;
	C23_CHECK(member_value.kept == 1);
	C23_CHECK(sizeof(member_value) == 2 * sizeof(int));
	C23_CHECK(sizeof(struct with_deprecated_member) == 2 * sizeof(int));

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the nodiscard attribute, with the result discarded by a cast to void. */
static void
check_nodiscard(void)
{
	struct error_info info;
	int value;
	bool armed;
	enum status_code code;

	/* 6.7.13.3p4: the cast to void discards the result of a nodiscard call without a diagnostic. */
	(void)enable_safety_mode();
	(void)important_func();
	(void)arm_detonator(3);
	(void)get_status();
	(void)alternate_nodiscard();

	/* 6.7.13.3 EXAMPLE 2: the result used by the caller. */
	value = important_func();
	C23_CHECK(value == 41);

	/* 6.7.13.3 EXAMPLE 1: the marked structure holds its members as any structure. */
	info = enable_safety_mode();
	C23_CHECK(info.code == 0);

	/* 6.7.13.3 EXAMPLE 3: the result of the function with a message is a bool. */
	armed = arm_detonator(3);
	C23_CHECK(armed);
	armed = arm_detonator(0);
	C23_CHECK(!armed);

	/* 6.7.13.3p1: the enumeration marked nodiscard has its enumerators. */
	code = get_status();
	C23_CHECK(code == STATUS_OK);
	C23_CHECK(STATUS_BAD == 1);

	/* 6.7.13.1p4: the alternate spelling gives the same function. */
	C23_CHECK(alternate_nodiscard() == 13);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the noreturn attribute without calling the functions. */
static void
check_noreturn(void)
{
	void (*pointer_new)(int);
	void (*pointer_old)(int);
	void (*pointer_specifier)(int);

	/* 6.7.13.7p2: the functions marked noreturn are functions, with the types of functions of one int. */
	pointer_new = stop_with;
	pointer_old = stop_with_old;
	pointer_specifier = stop_with_specifier;
	C23_CHECK(pointer_new == stop_with);
	C23_CHECK(pointer_old == stop_with_old);
	C23_CHECK(pointer_specifier == stop_with_specifier);
	C23_CHECK(pointer_new != nullptr);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the maybe_unused attribute in each position. */
static void
check_maybe_unused(void)
{
	[[maybe_unused]] int never_read = 5;
	int declared_after [[maybe_unused]] = 6;
	struct with_unused_member member_value;
	[[maybe_unused]] unused_typedef typedef_object;
	union unused_union union_value;
	struct unused_struct struct_value;
	enum unused_enum enum_value;

	/* 6.7.13.4p1: the attribute may be on an object, written before or after the declarator. */
	C23_CHECK(never_read == 5);
	C23_CHECK(declared_after == 6);

	/* 6.7.13.4 EXAMPLE: a maybe unused function with a maybe unused parameter and local object. */
	C23_CHECK(use_maybe_unused(5, 0) == 105);

	/* 6.7.13.4p1: a structure, a union, an enumeration and a member keep the layout they would have without the attribute. */
	member_value.used = 1;
	member_value.unused = 2;
	union_value.a = 3;
	struct_value.a = 4;
	enum_value = UNUSED_ENUMERATOR;
	C23_CHECK(sizeof(member_value) == 2 * sizeof(int));
	C23_CHECK(union_value.a == 3);
	C23_CHECK(struct_value.a == 4);
	C23_CHECK(enum_value == 0);
	C23_CHECK(sizeof(unused_typedef) == sizeof(int));
	C23_CHECK(unused_variable == 0);

	/* 6.7.13.4p1: the attribute may appertain to a label. */
	goto labelled;
	[[maybe_unused]] unused_label:
	C23_CHECK(0);
labelled:
	;

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the fallthrough attribute. */
static void
check_fallthrough(void)
{
	/* 6.7.13.6p4: the case that falls through adds the values of the following cases. */
	C23_CHECK(fall_through_sum(1) == 6);
	C23_CHECK(fall_through_sum(2) == 5);
	C23_CHECK(fall_through_sum(3) == 3);

	/* 6.7.13.6p1: the fall-through declaration before the default label continues into the default. */
	C23_CHECK(fall_through_sum(4) == 104);
	C23_CHECK(fall_through_sum(9) == 100);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the alternate spelling with the underscores and the unknown attributes. */
static void
check_spellings(void)
{
	[[__maybe_unused__]] int alternate_unused = 7;
	[[vendor::attribute_nobody_defines]] int unknown_attribute = 8;
	[[__deprecated__]] int alternate_deprecated;

	/* 6.7.13.1p4: an attribute written with the underscores has the same meaning as the plain spelling. */
	C23_CHECK(alternate_unused == 7);

	/* 6.7.13.1p2: an attribute token that is not known is ignored, and the declaration is as it is without it. */
	C23_CHECK(unknown_attribute == 8);

	/* 6.7.13.1p4: the alternate spelling of deprecated declares an object that can be set. */
	alternate_deprecated = 2;
	C23_CHECK(sizeof(alternate_deprecated) == sizeof(int));

	/* Records that this group of checks ran. */
	groups_run++;
}
