#!/bin/sh
# Mutation check of tests/libc-stdio-signal-host-test.sh.
#
#   sh tests/libc-stdio-signal-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of one of the files of src/libc;
# the test must FAIL for it.  Prints `Mn: KILLED` or
# `Mn: SURVIVED`/`NOT APPLIED`/`CANNOT BUILD` and a last line with the outcome;
# exits 1 unless every mutation was killed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-stdio-signal-mut}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
survived=0

# mutate ID VARIABLE FILE PERL-EXPRESSION [VARIANT]: applies the expression to a
# copy of the file and runs the test with the variable naming the copy, built
# with gcc or as VARIANT says.
mutate() {
	id=$1
	variable=$2
	file=$3
	mkdir -p "$WORK/$id"
	perl -0pe "$4" "$ROOT/src/libc/$file" >"$WORK/$id/$file"
	if cmp -s "$ROOT/src/libc/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	env "$variable=$WORK/$id/$file" VARIANTS="${5:-gcc}" WORK="$WORK/$id/work" \
		sh "$ROOT/tests/libc-stdio-signal-host-test.sh" >"$WORK/$id.log" 2>&1
	case $? in
	0)
		echo "$id: SURVIVED"
		survived=$((survived + 1))
		;;
	1)
		echo "$id: KILLED ($(grep -c '^FAIL ' "$WORK/$id.log") checks failed)"
		;;
	*)
		echo "$id: CANNOT BUILD"
		survived=$((survived + 1))
		;;
	esac
}

# M1: fread retries a read that a signal cut.
mutate M1 POSIX_C posix.c 's/(\t\tstream->error = 1;\n\t\tbreak;\n\t\}\nread_done:)/\t\tif (errno == EINTR)\n\t\t\tcontinue;\n$1/'
# M2: getdelim gives the line that was cut.
mutate M2 OPENBSD_C openbsd.c 's/if \(byte == EOF\) \{\n\t\tended/if (0) {\n\t\tended/'
# M3: fgets gives the line that was cut.
mutate M3 POSIX_C posix.c 's/if \(c == EOF\) \{\n\t\tended/if (0) {\n\t\tended/'
# M4: fgetln gives the line that was cut.
mutate M4 STDIO_EXTRA_C stdio-extra.c 's/if \(character == EOF\) \{\n\t\tended/if (0) {\n\t\tended/'
# M5: fgetws gives the line that was cut.
mutate M5 WIDE_EXTRA_C wide-extra.c 's/if \(c == WEOF\) \{\n\t\tended/if (0) {\n\t\tended/'
# M6 to M9: the error indicator, which an earlier read may have left, is taken
# for the failure of this one.
mutate M6 OPENBSD_C openbsd.c 's/ended = feof\(stream\);/ended = !ferror(stream);/'
mutate M7 POSIX_C posix.c 's/(if \(c == EOF\) \{\n\t\t)ended = feof\(stream\);/$1ended = !ferror(stream);/'
mutate M8 STDIO_EXTRA_C stdio-extra.c 's/ended = feof\(stream\);/ended = !ferror(stream);/'
mutate M9 WIDE_EXTRA_C wide-extra.c 's/ended = feof\(stream\);/ended = !ferror(stream);/'
# M10: fgetwc calls a read that failed a bad sequence.
mutate M10 WIDE_C wide.c 's/if \(initial == 0 && ended != 0\)/if (initial == 0)/'
# M11: a formatted read calls a read that failed a bad sequence.
mutate M11 SCAN_C scan.c 's/\t\terrno = source->error;\n//'
# M12: a formatted read counts an item that was cut.
mutate M12 SCAN_C scan.c 's/if \(source->failed != 0 && spec->conversion != .n.\) \{/if (0) {/'
# M13: it reads on after a read that failed.
mutate M13 SCAN_C scan.c 's/if \(source->failed != 0\)\n\t\treturn EOF;/if (0)\n\t\treturn EOF;/'
# M14: a read that fails in the white space of a format is no failure at all.
mutate M14 SCAN_C scan.c 's/(errno = source->error;\n)\t\toutcome = SCAN_INPUT_FAILURE;\n/$1/'
# M15 and M16: a number that was cut is stored, though it is not counted.
mutate M15 SCAN_C scan.c 's/target != NULL && source->failed == 0/target != NULL/'
mutate M16 SCAN_C scan.c 's/if \(error == 0 && source->failed == 0\)/if (error == 0)/'
# M17: the error indicator that an earlier read left makes the end a failure.
mutate M17 SCAN_C scan.c 's/ended = feof\(source->stream\);/ended = !ferror(source->stream);/'
# M18 and M19: a wide-character call reads past the last character of an item.
mutate M18 SCAN_C scan.c 's/source->characters == 0 \|\| source->tail == 0/source->characters == 0/'
mutate M19 SCAN_C scan.c 's/source->characters != 0 && source->tail != 0/source->characters != 0/'
# M20: the buffer of an item that was cut is not freed, which the sanitizer sees.
mutate M20 SCAN_C scan.c 's/(spec->conversion != .n.\) \{\n)\t\tscan_sink_release\(&sink\);\n/$1/' gcc-san
# M21: a byte given back inside a character is no longer still to come.
mutate M21 SCAN_C scan.c 's/\} else \{\n\t\tsource->tail\+\+;\n\t\}/}/'
# M22: a wide-character call waits for the rest of a character where every byte
# is one.
mutate M22 SCAN_C scan.c 's/source->characters != 0 && MB_CUR_MAX > 1/source->characters != 0/'
# M23: only an item that was stored makes a later failure no EOF.
mutate M23 SCAN_C scan.c 's/SCAN_INPUT_FAILURE && converted == 0/SCAN_INPUT_FAILURE && assigned == 0/'
# M24: %n stores nothing more and fails after a read that failed.
mutate M24 SCAN_C scan.c 's/ && spec->conversion != .n.\) \{/) {/'
# M25 and M26: %n or %% is taken for a conversion.
mutate M25 SCAN_C scan.c 's/if \(spec.conversion == .n. \|\| spec.conversion == .%.\)/if (spec.conversion == 37)/'
mutate M26 SCAN_C scan.c 's/if \(spec.conversion == .n. \|\| spec.conversion == .%.\)/if (spec.conversion == 110)/'
# M27: white space of the format stops at a read that failed.
mutate M27 SCAN_C scan.c 's/(\(void\)scan_skip_space\(source\);\n)/$1\t\t\tif (source->failed != 0)\n\t\t\t\tbreak;\n/'
# M28: a word that spells infinity waits for what follows it.
mutate M28 SCAN_C scan.c 's/(last = scan_is_letter\(character, .y.\);\n)/$1\tif (matched == 7U && last != 0)\n\t\tscan_unget(source, scan_get(source));\n\tif (source->failed != 0)\n\t\treturn EINVAL;\n/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived not killed"
exit 1
