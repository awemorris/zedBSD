#!/bin/sh
# Compiles small translation units against include/libc to check which names
# the string, stdlib, stat, netinet and pwd headers show, by default and under
# a strict POSIX feature-test macro.
#
#   sh tests/libc-header-visibility-host-test.sh [WORKDIR]
#
# The last line is `libc-header-visibility-host-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-header-visibility}
mkdir -p "$WORK" || exit 2
CFLAGS="-std=gnu11 -fsyntax-only -Wall -Wextra -Werror -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
fail=0

# expect_ok NAME EXTRA_FLAGS  (source on stdin)
expect_ok() {
	cat > "$WORK/$1.c"
	if cc $CFLAGS $2 "$WORK/$1.c" 2> "$WORK/$1.err"; then
		echo "ok   $1"
	else
		echo "FAIL $1 (should compile)"; cat "$WORK/$1.err"; fail=1
	fi
}
# expect_bad NAME EXTRA_FLAGS  (source on stdin)
expect_bad() {
	cat > "$WORK/$1.c"
	if cc $CFLAGS $2 "$WORK/$1.c" 2> "$WORK/$1.err"; then
		echo "FAIL $1 (should not compile)"; fail=1
	else
		echo "ok   $1"
	fi
}

expect_ok string_default "" <<'EOT'
#include <string.h>
void f(char *s, void *p)
{
	(void)ffs(1); (void)ffsl(1L); (void)ffsll(1LL);
	(void)index(s, 'a'); (void)rindex(s, 'a');
	(void)bcmp(s, s, 1); explicit_bzero(p, 1);
}
EOT
expect_ok stdlib_mktemp "" <<'EOT'
#include <stdlib.h>
char *f(char *s) { return mktemp(s); }
EOT
expect_ok stat_s_iread "" <<'EOT'
#include <sys/stat.h>
int f(void) { return S_IREAD | S_IWRITE | S_IEXEC; }
_Static_assert(S_IREAD == S_IRUSR && S_IWRITE == S_IWUSR && S_IEXEC == S_IXUSR, "");
EOT
expect_ok in6_are_addr_equal "" <<'EOT'
#include <netinet/in.h>
int f(struct in6_addr *a, struct in6_addr *b) { return IN6_ARE_ADDR_EQUAL(a, b); }
EOT
expect_ok pwd_guard "" <<'EOT'
#include <pwd.h>
#ifndef _PWD_H
#error _PWD_H missing
#endif
EOT
expect_ok string_bsd_source "-D_POSIX_C_SOURCE=202405L -D_BSD_SOURCE" <<'EOT'
#include <string.h>
int f(char *s) { return ffs(1) + (index(s, 'a') != 0); }
EOT

expect_bad string_strict_index "-D_POSIX_C_SOURCE=202405L" <<'EOT'
#include <string.h>
char *f(char *s) { return index(s, 'a'); }
EOT
expect_bad stdlib_strict_mktemp "-D_POSIX_C_SOURCE=202405L" <<'EOT'
#include <stdlib.h>
char *f(char *s) { return mktemp(s); }
EOT
expect_bad stat_strict_s_iread "-D_POSIX_C_SOURCE=202405L" <<'EOT'
#include <sys/stat.h>
int f(void) { return S_IREAD; }
EOT

if [ $fail -eq 0 ]; then
	echo "libc-header-visibility-host-test: PASS"
else
	echo "libc-header-visibility-host-test: FAIL"; exit 1
fi
