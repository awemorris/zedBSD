#!/bin/sh
# Mutation check of tests/libc-gettext-host-test.sh.
#
#   sh tests/libc-gettext-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/locale.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`/`NOT APPLIED` and a last
# line with the count; exits 1 if any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-gettext-mut}
mkdir -p "$WORK" || exit 2
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of locale.c and runs the test.
mutate() {
	id=$1
	expr=$2
	mkdir -p "$WORK/$id"
	perl -0pe "$expr" "$ROOT/src/libc/locale.c" > "$WORK/$id/locale.c"
	if cmp -s "$ROOT/src/libc/locale.c" "$WORK/$id/locale.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/libc-gettext-host-test.sh" "$WORK/$id/locale.c" "$WORK/$id/work" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	fi
}

# M1: a C or POSIX locale is searched for a catalog like any other.
mutate M1 's/if \(locale_name_is_c\(locale_name\)\)\n\t\treturn NULL;/if (0)\n\t\treturn NULL;/'
# M2: LANGUAGE is not read.
mutate M2 's/list = getenv\("LANGUAGE"\);/list = NULL;/'
# M3: the path always names LC_MESSAGES.
mutate M3 's/message_category_names\[category\];/message_category_names[5];/'
# M4: a C name in LANGUAGE does not end the list.
mutate M4 's/if \(locale_name_is_c\(entry\)\)\n\t\t\t\treturn NULL;/if (0)\n\t\t\t\treturn NULL;/'
# M5: the Plural-Forms expression is not used.
mutate M5 's/if \(catalog->plural_valid &&/if (0 \&\&/'
# M6: a result beyond nplurals is used as it is.
mutate M6 's/return form < catalog->plural_forms \? form : 0UL;/return form;/'
# M7: - is read as +.
mutate M7 's/\{PLURAL_ADD, PLURAL_SUBTRACT\}/{PLURAL_ADD, PLURAL_ADD}/'
# M8: - is not an operator.
mutate M8 's/add_spellings\[\] = \{"\+", "-", NULL\}/add_spellings[] = {"+", NULL}/'
# M9: && and || always evaluate the right side as the left side decides the wrong way.
mutate M9 's/\(node->operation == PLURAL_AND\) == \(left == 0\)/(node->operation == PLURAL_AND) != (left == 0)/'
# M10: only the name as given is tried, not its shorter forms.
mutate M10 's/for \(mask = present \+ 1U; mask-- != 0;\)/for (mask = present + 1U; mask-- != 0 \&\& mask == present;)/'
# M11: a name with a slash is used.
mutate M11 's/if \(strchr\(name, \x27\/\x27\) != NULL\)/if (0)/'
# M13: errno is not restored after a translation.
mutate M13 's/if \(translated != NULL\) \{\n\t\terrno = saved_errno;/if (translated != NULL) {/'
# M14: errno is not restored after no translation.
mutate M14 's/fallback:\n\terrno = saved_errno;/fallback:/'
# M15: the rule of two forms is n > 1 when the catalog has no expression.
mutate M15 's/return n != 1UL \? 1UL : 0UL;/return n > 1UL ? 1UL : 0UL;/'
# M16: division by zero is not an error.
mutate M16 's/if \(right == 0\)\n\t\t\treturn 0;/if (right == 0)\n\t\t\tright = 1;/'
# M17: left-to-right grouping of a chain becomes right-to-left for the first level.
mutate M17 's/left = plural_node_add\(parser, \(unsigned\)operation, 0, left,\n\t\t\t\t       right, 0\);/left = plural_node_add(parser, (unsigned)operation, 0, right,\n\t\t\t\t       left, 0);/'
# M18: the list of LANGUAGE is only used when the locale is not C.UTF-8 either (it is never used).
mutate M18 's/if \(list != NULL && list\[0\] != \x27\\0\x27 &&/if (0 \&\& list != NULL \&\& list[0] != \x27\\0\x27 \&\&/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived survived or not applied"
exit 1
