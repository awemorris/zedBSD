#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree:
# tests/sudo-host-test.c (sudo's parts that work on their arguments, and its
# reading of the group file), tests/sudo-flow-host-test.c (the run of sudo from
# its command line to the exec, with stand-ins for the accounts, the terminal,
# the log and the process) and tests/sudo-process-host-test.c (process.c with
# stand-ins for the system calls).  The memory of authentications has its own,
# tests/sudo-remember-host-test.sh.  The compiler is $CC, cc by default.  The
# last line is `sudo-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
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
#include <time.h>
extern const char *sudo_test_group_file;
extern const char *sudo_test_memory;
extern uid_t sudo_test_owner;
extern const char *sudo_test_sudoers;
extern const char *sudo_test_repair;
int test_clock_gettime(clockid_t, struct timespec *);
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
uid_t test_geteuid(void);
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
#define geteuid test_geteuid
#define setpgid test_setpgid
#define chdir test_chdir
#define execve test_execve
#define gethostname test_gethostname
#define clock_gettime(clock, time) test_clock_gettime(clock, time)
EOF
flow="$flags -I$out/include -DACCOUNT_GROUP_FILE=sudo_test_group_file"
flow="$flow -DREMEMBER_DIRECTORY=sudo_test_memory -DREMEMBER_OWNER=sudo_test_owner"
flow="$flow -DSUDOERS_PATH=sudo_test_sudoers -DSUDOERS_OWNER=sudo_test_owner -DSUDOERS_REPAIR_PATH=sudo_test_repair"
objects=
for source in sudo/main sudo/authenticate sudo/record sudo/options sudo/prompt sudo/environment sudo/command \
    sudo/groups sudo/remember sudo/sudoers-read sudo/sudoers-parse sudo/sudoers-match sudo/sudoers-list \
    login/verify common/account; do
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

# sudo's own process: its system calls are the process test's, through this header.
cat > "$out/include/process-stand-ins.h" <<'EOF' || exit 2
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stddef.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
uid_t test_getuid(void);
gid_t test_getgid(void);
uid_t test_geteuid(void);
int test_getgroups(int, gid_t *);
mode_t test_umask(mode_t);
int test_setresuid(uid_t, uid_t, uid_t);
int test_setgroups(size_t, const gid_t *);
int test_setgid(gid_t);
int test_setuid(uid_t);
int test_fcntl(int, int, ...);
int test_open(const char *, int, ...);
int test_close(int);
int test_ioctl(int, unsigned long, ...);
int test_getrlimit(int, struct rlimit *);
int test_setrlimit(int, const struct rlimit *);
int test_closefrom(int);
int test_setitimer(int, const struct itimerval *, struct itimerval *);
int test_sigaction(int, const struct sigaction *, struct sigaction *);
int test_sigprocmask(int, const sigset_t *, sigset_t *);
int test_fstat(int, struct stat *);
int test_isatty(int);
char *test_ttyname(int);
pid_t test_getpid(void);
#define getuid() test_getuid()
#define getgid() test_getgid()
#define geteuid() test_geteuid()
#define getgroups(size, list) test_getgroups(size, list)
#define umask(mask) test_umask(mask)
#define setresuid(real, effective, saved) test_setresuid(real, effective, saved)
#define setgroups(count, list) test_setgroups(count, list)
#define setgid(gid) test_setgid(gid)
#define setuid(uid) test_setuid(uid)
#define fcntl(...) test_fcntl(__VA_ARGS__)
#define open(...) test_open(__VA_ARGS__)
#define close(descriptor) test_close(descriptor)
#define ioctl(...) test_ioctl(__VA_ARGS__)
#define getrlimit(resource, limit) test_getrlimit(resource, limit)
#define setrlimit(resource, limit) test_setrlimit(resource, limit)
#define closefrom(low) test_closefrom(low)
#define setitimer(which, value, old) test_setitimer(which, value, old)
#define sigaction(number, action, old) test_sigaction(number, action, old)
#define sigprocmask(how, set, old) test_sigprocmask(how, set, old)
#define fstat(descriptor, status) test_fstat(descriptor, status)
#define isatty(descriptor) test_isatty(descriptor)
#define ttyname(descriptor) test_ttyname(descriptor)
#define getpid() test_getpid()
EOF
# shellcheck disable=SC2086
${CC:-cc} $flags -idirafter include -include "$out/include/process-stand-ins.h" \
    -c userland/base/sudo/process.c -o "$out/process.o" &&
    ${CC:-cc} $flags -idirafter include tests/sudo-process-host-test.c "$out/process.o" -o "$out/process" ||
	{ echo "sudo-host-test: FAIL (build)"; exit 2; }

# The tests keep their own strings to the end; the parts under test allocate only what a run of sudo keeps.
failed=0
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test" "$out" || failed=1
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/flow" "$TMPDIR" || failed=1
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/process" || failed=1
if [ "$failed" != 0 ]; then
	echo "sudo-host-test: FAIL"
	exit 1
fi
echo "sudo-host-test: PASS"
