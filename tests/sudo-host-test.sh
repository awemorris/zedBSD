#!/bin/sh
# Builds and runs tests/sudo-host-test.c (sudo's parts that work on their
# arguments, and its reading of the group file) and tests/sudo-flow-host-test.c
# (the run of sudo from its command line to the exec, with stand-ins for the
# accounts, the terminal, the log and the process) under ASan and UBSan, from
# the top of the tree.  The compiler is $CC, cc by default.  The last line is
# `sudo-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
#   sh tests/sudo-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/sudo-host}
mkdir -p "$out" || exit 2
TMPDIR=$(cd "$out" && pwd) || exit 2
export TMPDIR

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I."

# groups.c reads the file the test names instead of /etc/group.
printf 'extern const char *sudo_test_group_file;\n' > "$out/group-path.h" || exit 2
${CC:-cc} $flags -DACCOUNT_GROUP_FILE=sudo_test_group_file -include "$out/group-path.h" \
    -c userland/base/sudo/groups.c -o "$out/groups.o" ||
	{ echo "sudo-host-test: FAIL (build)"; exit 2; }
${CC:-cc} $flags \
    userland/base/sudo/options.c userland/base/sudo/prompt.c \
    userland/base/sudo/environment.c userland/base/sudo/record.c \
    userland/base/common/account.c \
    tests/sudo-host-test.c "$out/groups.o" -o "$out/test" -lcrypt ||
	{ echo "sudo-host-test: FAIL (build)"; exit 2; }
# The run of sudo: the system calls it makes are the flow test's, through this header.
mkdir -p "$out/include" || exit 2
cat > "$out/include/readpassphrase.h" <<'EOF' || exit 2
#ifndef LIBC_READPASSPHRASE_H
#define LIBC_READPASSPHRASE_H
#include <stddef.h>
#define RPP_ECHO_OFF    0x00
#define RPP_REQUIRE_TTY 0x02
#define RPP_STDIN       0x20
char *readpassphrase(const char *, char *, size_t, int);
#endif
EOF
cat > "$out/include/flow-stand-ins.h" <<'EOF' || exit 2
#include <grp.h>
#include <pwd.h>
#include <shadow.h>
#include <syslog.h>
#include <unistd.h>
extern const char *sudo_test_group_file;
int test_getpwnam_r(const char *, struct passwd *, char *, size_t, struct passwd **);
int test_getpwuid_r(uid_t, struct passwd *, char *, size_t, struct passwd **);
int test_getgrnam_r(const char *, struct group *, char *, size_t, struct group **);
int test_getgrgid_r(gid_t, struct group *, char *, size_t, struct group **);
struct group *test_getgrnam(const char *);
int test_getspnam_r(const char *, struct spwd *, char *, size_t, struct spwd **);
void test_syslog(int, const char *, ...);
void test_openlog(const char *, int, int);
void test_closelog(void);
unsigned int test_sleep(unsigned int);
pid_t test_fork(void);
int test_setpgid(pid_t, pid_t);
int test_chdir(const char *);
int test_execve(const char *, char *const[], char *const[]);
int test_gethostname(char *, size_t);
#define getpwnam_r test_getpwnam_r
#define getpwuid_r test_getpwuid_r
#define getgrnam_r test_getgrnam_r
#define getgrgid_r test_getgrgid_r
#define getgrnam test_getgrnam
#define getspnam_r test_getspnam_r
#define syslog test_syslog
#define openlog test_openlog
#define closelog test_closelog
#define sleep test_sleep
#define fork test_fork
#define setpgid test_setpgid
#define chdir test_chdir
#define execve test_execve
#define gethostname test_gethostname
EOF
flow="$flags -I$out/include -DACCOUNT_GROUP_FILE=sudo_test_group_file"
objects=
for source in sudo/main sudo/authenticate sudo/record sudo/options sudo/prompt sudo/environment sudo/command \
    sudo/groups login/verify common/account; do
	object=$out/flow-$(echo "$source" | tr / -).o
	renamed=
	[ "$source" = sudo/main ] && renamed=-Dmain=sudo_main
	# shellcheck disable=SC2086
	${CC:-cc} $flow $renamed -include "$out/include/flow-stand-ins.h" -c "userland/base/$source.c" -o "$object" ||
		{ echo "sudo-host-test: FAIL (build)"; exit 2; }
	objects="$objects $object"
done
# shellcheck disable=SC2086
${CC:-cc} $flow tests/sudo-flow-host-test.c $objects -o "$out/flow" -lcrypt ||
	{ echo "sudo-host-test: FAIL (build)"; exit 2; }

# The tests keep their own strings to the end; the parts under test allocate only what a run of sudo keeps.
failed=0
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test" "$out" || failed=1
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/flow" "$TMPDIR" || failed=1
if [ "$failed" != 0 ]; then
	echo "sudo-host-test: FAIL"
	exit 1
fi
echo "sudo-host-test: PASS"
