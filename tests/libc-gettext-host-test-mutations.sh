#!/bin/sh
# Mutation check of tests/libc-gettext-host-test.sh.
#
#   sh tests/libc-gettext-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/locale.c or src/libc/catalog.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`/`NOT APPLIED` and a last
# line with the count; exits 1 if any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-gettext-mut}
mkdir -p "$WORK" || exit 2
survived=0

# mutate_file ID FILE PERL-EXPRESSION: applies the expression to a copy of FILE (locale.c or
# catalog.c) and runs the test with the copy in its place.
mutate_file() {
	id=$1
	file=$2
	expr=$3
	mkdir -p "$WORK/$id"
	perl -0pe "$expr" "$ROOT/src/libc/$file" > "$WORK/$id/$file"
	if cmp -s "$ROOT/src/libc/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if [ "$file" = locale.c ]; then
		locale_c=$WORK/$id/locale.c
		catalog_c=$ROOT/src/libc/catalog.c
	else
		locale_c=$ROOT/src/libc/locale.c
		catalog_c=$WORK/$id/catalog.c
	fi
	if sh "$ROOT/tests/libc-gettext-host-test.sh" "$locale_c" "$WORK/$id/work" "$catalog_c" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	fi
}

# mutate ID PERL-EXPRESSION: a mutation of src/libc/locale.c.
mutate() {
	mutate_file "$1" locale.c "$2"
}

# mutate_catalog ID PERL-EXPRESSION: a mutation of src/libc/catalog.c.
mutate_catalog() {
	mutate_file "$1" catalog.c "$2"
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

# M19: the templates of NLSPATH are not used by the gettext family.
mutate M19 's/decided = message_lookup_nlspath\(domain, locale_name, identifier,\s+number, plural, &translated\);/decided = 0;/'
# M20: NLSPATH is tried after LANGUAGE.
mutate M20 's/decided = message_lookup_nlspath\(domain, locale_name, identifier,\s+number, plural, &translated\);/decided = 0;/; s/(\n)(\treturn message_lookup_name\(domain, category_name, locale_name,)/$1\tdecided = message_lookup_nlspath(domain, locale_name, identifier, number, plural, &translated);\n\tif (decided)\n\t\treturn translated;\n$2/'
# M21: NLSPATH is tried before the C and POSIX locales are left out.
mutate M21 's/if \(locale_name_is_c\(locale_name\)\)\n\t\treturn NULL;\n//; s/(\tif \(decided\)\n\t\treturn translated;\n)/$1\tif (locale_name_is_c(locale_name))\n\t\treturn NULL;\n/'
# M22: the gettext family reads NLSPATH of a process with privileges.
mutate M22 's/value = secure_getenv\("NLSPATH"\);/value = getenv("NLSPATH");/'
# M23: catopen reads NLSPATH of a process with privileges.
mutate_catalog M23 's/value = secure_getenv\("NLSPATH"\);/value = getenv("NLSPATH");/'
# M24: %l is the whole locale name.
mutate M24 's/text = parts\.language;\n\t\t\t\ttext_length = parts\.language_length;/text = parts.whole;\n\t\t\t\ttext_length = parts.whole_length;/'
# M25: %c keeps the dot.
mutate M25 's/parts->codeset = dot \+ 1;\n\t\tparts->codeset_length = \(size_t\)\(modifier - \(dot \+ 1\)\);/parts->codeset = dot;\n\t\tparts->codeset_length = (size_t)(modifier - dot);/'
# M26: %% is nothing.
mutate M26 's/(\/\* "%%" is one \x27%\x27\. \*\/\n\t\t\t\ttext_length = )1;/${1}0;/'
# M27: an empty template is passed over.
mutate M27 's/if \(length == 0\) \{\n\t\ttemplate = "%N";\n\t\tlength = 2;\n\t\}/if (length == 0)\n\t\treturn 0;/'
# M28: a locale name with a slash is used.
mutate M28 's/if \(slash != NULL\)\n\t\treturn;/if (0)\n\t\treturn;/'
# M29: an empty NLSPATH of catopen is not a template, only the default path follows.
mutate_catalog M29 's/if \(value != NULL\) \{/if (value != NULL \&\& value[0] != \x27\\0\x27) {/'
# M30: catopen takes "C" for a locale that is not set.
mutate_catalog M30 's/if \(locale != NULL && \*locale == \x27\\0\x27\)\n\t\tlocale = NULL;/if (locale == NULL || *locale == \x27\\0\x27)\n\t\tlocale = "C";/'
# M31: a catalog of NLSPATH without the message does not decide the lookup.
mutate M31 's/(lookup->plural\);\n\n\t\/\* Accepted: the first valid catalog decides the lookup\. \*\/\n\treturn )1;/${1}lookup->translated != NULL;/'
# M32: a template that does not fit ends the walk.
mutate M32 's/(\/\* Offers the pathname, unless the template did not fit\. \*\/\n)(\t\tif \(fits\) \{)/$1\t\tif (!fits)\n\t\t\treturn 0;\n$2/'
# M33: catopen does not go on to the default path.
mutate_catalog M33 's/found = __zed_nlspath_search\(CATALOG_DEFAULT_PATH, name, locale,\s+catalog_try_path, &catalog\);/found = 0;/'
# M34: catopen looks in the default path before NLSPATH.
mutate_catalog M34 's/(\tvalue = secure_getenv\("NLSPATH"\);)/\tfound = __zed_nlspath_search(CATALOG_DEFAULT_PATH, name, locale, catalog_try_path, &catalog);\n\tif (found)\n\t\treturn catalog;\n$1/'
# M35: a locale name with no language is used.
mutate M35 's/if \(locale\[0\] == \x27\\0\x27 \|\| locale\[0\] == \x27_\x27 \|\| locale\[0\] == \x27\.\x27 \|\|\n\t    locale\[0\] == \x27@\x27\)\n\t\treturn;/if (0)\n\t\treturn;/'
# M36: a dot or an underscore is looked for behind the at sign too.
mutate M36 's/memchr\(locale, \x27\.\x27, \(size_t\)\(modifier - locale\)\)/memchr(locale, \x27.\x27, whole_length)/; s/memchr\(locale, \x27_\x27, \(size_t\)\(modifier - locale\)\)/memchr(locale, \x27_\x27, whole_length)/'
# M37: catopen of an empty name fails with EINVAL.
mutate_catalog M37 's/(\*name == \x27\\0\x27\) \{\n\t\terrno = )ENOENT;/${1}EINVAL;/'
# M38: a catalog that could not be opened for another reason is remembered too.
mutate M38 's/if \(errno == ENOENT \|\| errno == ENOTDIR\)\n\t\t\tmissing_catalog_add\(path, generation\);/missing_catalog_add(path, generation);/'
# M39: bindtextdomain does not forget the missing catalogs.
mutate M39 's/(result = binding->directory;\n)\tmissing_catalog_forget_locked\(\);/$1/'
# M40: setlocale does not forget the missing catalogs.
mutate M40 's/(\n\t\tglobal_category\[i\] = locale;\n)\tmissing_catalog_forget_locked\(\);/$1/'
# M41: a missing catalog is opened again every time.
mutate M41 's/if \(missing\)\n\t\treturn NULL;/if (0)\n\t\treturn NULL;/'
# M42: a relative path is remembered.
mutate M42 's/if \(path\[0\] != \x27\/\x27\)\n\t\treturn;/if (0)\n\t\treturn;/'
# M43: a path too long is copied into the table anyway.
mutate M43 's/if \(length >= MISSING_CATALOG_LENGTH\)\n\t\treturn;/if (0)\n\t\treturn;/'
# M44: the table does not start again from the first entry when it is full.
mutate M44 's/\(missing_catalog_next \+ 1U\) % MISSING_CATALOG_COUNT/missing_catalog_next + 1U/'
# M45: a lookup under way during a forget adds what it did not find.
mutate M45 's/if \(generation == missing_catalog_generation\) \{/if (generation == generation) {/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived survived or not applied"
exit 1
