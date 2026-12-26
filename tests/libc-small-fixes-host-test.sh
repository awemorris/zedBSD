#!/bin/sh
# Builds tests/libc-small-fixes-host-test.c over the real functions of
# src/libc and runs it under AddressSanitizer and UndefinedBehaviorSanitizer,
# then runs the regfree and header tests.
#
#   sh tests/libc-small-fixes-host-test.sh [WORKDIR]
#
# Each function is cut out of its source file and included with the name
# zed_<name> (the test file has the list); the regular expression sources are
# compiled whole with their names changed with -D<name>=zed_<name>.  The last line is
# `libc-small-fixes-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-small-fixes}
SRC=${SRC_LIBC:-$ROOT/src/libc}
mkdir -p "$WORK" || exit 2
SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"

# extract FILE LINE-REGEX PRECEDING: prints the function whose first line
# matches LINE-REGEX (with the line before it when PRECEDING is 1) up to the
# closing brace in column 0, or up to the end of a one-line body.
extract() {
	awk -v pat="$2" -v prev="$3" '
		{ line[NR] = $0 }
		END {
			for (i = 1; i <= NR; i++) {
				if (line[i] ~ pat) {
					if (prev == 1) print line[i - 1]
					for (j = i; j <= NR; j++) {
						print line[j]
						if (line[j] == "}" || line[j] ~ /^\{ .*\}$/)
							break
					}
					exit
				}
			}
		}' "$1"
}

: >"$WORK/functions.inc"
add() {
	body=$(extract "$1" "$2" "$3")
	if [ -z "$body" ]; then
		echo "cannot find $2 in $1"
		exit 2
	fi
	printf '%s\n\n' "$body" >>"$WORK/functions.inc"
}
add "$SRC/posix.c" '^fgets[(]$' 1
add "$SRC/posix.c" '^fileno[(]$' 1
add "$SRC/posix.c" '^funopen[(]$' 1
add "$SRC/stdio-extra.c" '^remove[(]' 1
add "$SRC/string.c" '^strdup[(]' 1
add "$SRC/stdlib-extra.c" '^void [*]reallocf[(]' 0
add "$SRC/xsi-process.c" '^ftok[(]' 1
add "$SRC/wide-extra.c" '^uchar32_internal_state[(]' 1
add "$SRC/wide-extra.c" '^mbrtoc32[(]' 1
add "$SRC/wide-extra.c" '^c32rtomb[(]' 1
add "$SRC/account.c" '^account_read_line[(]$' 1
add "$SRC/account.c" '^split_fields[(]$' 1
add "$SRC/account.c" '^shadow_number[(]$' 1
add "$SRC/account.c" '^shadow_expire[(]$' 1
add "$SRC/account.c" '^getspnam_r[(]$' 1

# The memory streams: memstream.c over the zedBSD headers, with funopen and the
# stream functions it calls provided by the test.
ZFLAGS="-std=gnu11 -O1 -g $SAN -Wall -Wextra -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
MEMRENAME="-Dfmemopen=zed_fmemopen -Dopen_memstream=zed_open_memstream -Dopen_wmemstream=zed_open_wmemstream -Dfunopen=zed_funopen -Dfclose=zed_fclose -Dsetvbuf=zed_setvbuf -Dfseek=zed_fseek -Dfwide=zed_fwide"
cc $ZFLAGS $MEMRENAME -c "$SRC/memstream.c" -o "$WORK/memstream.o" || exit 2

WARN="-Wall -Wextra -Werror -Wno-address -Wno-tautological-pointer-compare -Wno-unused-function -Wno-unknown-warning-option"
cc -std=gnu11 -O1 -g -fno-pie -no-pie $SAN $WARN -D_GNU_SOURCE -I"$SRC" \
	-DFUNCTIONS_INC="\"$WORK/functions.inc\"" \
	"$ROOT/tests/libc-small-fixes-host-test.c" "$WORK/memstream.o" -o "$WORK/test" || exit 2
bad=0
TMPDIR=${TMPDIR:-$WORK} ASAN_OPTIONS=detect_leaks=1 "$WORK/test" || bad=1

# regfree: the regular expression sources over the zedBSD headers, the host's C library below.
RENAME="-Dregcomp=zed_regcomp -Dregfree=zed_regfree -Dregexec=zed_regexec -Dregerror=zed_regerror"
REGEX_OBJECTS=
for source in rx-base rx-set rx-tree rx-parse rx-prog rx-text rx-nfa rx-scan rx-resolve rx-walk rx-memo rx-search rx-chain rx-api rx-error; do
	cc $ZFLAGS $RENAME -Wno-unused-function -c "$SRC/regex/$source.c" -o "$WORK/$source.o" || exit 2
	REGEX_OBJECTS="$REGEX_OBJECTS $WORK/$source.o"
done
cc $ZFLAGS $RENAME -Wno-unused-function -DREGFREE_WITHOUT_LOCALE -c "$ROOT/tests/libc-regfree-host-test.c" -o "$WORK/regfree-test.o" || exit 2
cc $SAN -no-pie "$WORK/regfree-test.o" $REGEX_OBJECTS -o "$WORK/regfree-test" || exit 2
"$WORK/regfree-test" || bad=1

# The header: stdio.h and unistd.h together, fileno taken as a FILE * function.
cc -std=gnu11 -fsyntax-only -Wall -Wextra -Werror -nostdinc -isystem "$ROOT/include/libc" \
	-I"$ROOT/include" -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
	"$ROOT/tests/libc-fileno-header-host-test.c" >"$WORK/header.log" 2>&1
if [ $? -ne 0 ]; then
	echo "FAIL: libc-fileno-header-host-test.c does not compile"
	cat "$WORK/header.log"
	bad=1
fi
cc -std=gnu11 -fsyntax-only -Werror -nostdinc -isystem "$ROOT/include/libc" \
	-I"$ROOT/include" -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
	-DFILENO_ONLY_UNISTD "$ROOT/tests/libc-fileno-header-host-test.c" >"$WORK/header2.log" 2>&1
if [ $? -eq 0 ]; then
	echo "FAIL: fileno is declared by unistd.h alone"
	bad=1
fi

if [ $bad -eq 0 ]; then
	echo "libc-small-fixes-host-test: PASS"
else
	echo "libc-small-fixes-host-test: FAIL"
fi
exit $bad
