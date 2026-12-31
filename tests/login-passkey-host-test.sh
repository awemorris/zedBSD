#!/bin/sh
# Builds and runs, under ASan and UBSan, tests/login-passkey-host-test.c: the
# Secure PIN and recovery code of an account without a password, as
# userland/base/login/passkey-check.c asks passkey about it and as login and
# passwd (their main.c unchanged) use it.  passkey is a shell script of the
# test's, the accounts are the test's own, and no file of the host's is
# touched.
#
#   sh tests/login-passkey-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp.  The last line is "login-passkey-host-test.sh: PASS" or "FAIL".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
mkdir -p build/tmp || exit 2
out=${1:-$(mktemp -d build/tmp/login-passkey.XXXXXX)}
mkdir -p "$out/include" "$out/fake" || exit 2
out=$(cd "$out" && pwd) || exit 2
TMPDIR=$out
export TMPDIR

fail_build() {
	echo "login-passkey-host-test.sh: FAIL (build)"
	exit 2
}

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I."

cp include/libc/readpassphrase.h "$out/include/readpassphrase.h" || exit 2
cat > "$out/include/login-passkey-stand-ins.h" <<'EOF' || exit 2
#include <grp.h>
#include <pwd.h>
#include <shadow.h>
#include <stddef.h>
#include <syslog.h>
#include <termios.h>
#include <unistd.h>
#include <utmpx.h>
int test_getpwnam_r(const char *, struct passwd *, char *, size_t, struct passwd **);
int test_getspnam_r(const char *, struct spwd *, char *, size_t, struct spwd **);
struct passwd *test_getpwnam(const char *);
struct passwd *test_getpwuid(uid_t);
uid_t test_getuid(void);
uid_t test_geteuid(void);
int test_setgroups(size_t, const gid_t *);
int test_setgid(gid_t);
int test_setuid(uid_t);
int test_initgroups(const char *, gid_t);
struct utmpx *test_pututxline(const struct utmpx *);
int test_tcgetattr(int, struct termios *);
int test_tcsetattr(int, int, const struct termios *);
unsigned int test_sleep(unsigned int);
void test_syslog(int, const char *, ...);
void test_openlog(const char *, int, int);
#define getpwnam_r test_getpwnam_r
#define getspnam_r test_getspnam_r
#define getpwnam(name) test_getpwnam(name)
#define getpwuid(uid) test_getpwuid(uid)
#define getuid() test_getuid()
#define geteuid() test_geteuid()
#define setgroups(count, list) test_setgroups(count, list)
#define setgid(gid) test_setgid(gid)
#define setuid(uid) test_setuid(uid)
#define initgroups(name, gid) test_initgroups(name, gid)
#define pututxline(entry) test_pututxline(entry)
#define tcgetattr(descriptor, mode) test_tcgetattr(descriptor, mode)
#define tcsetattr(descriptor, how, mode) test_tcsetattr(descriptor, how, mode)
#define sleep(seconds) test_sleep(seconds)
#define syslog test_syslog
#define openlog test_openlog
/* zedBSD's closefrom says whether it could; the host's returns nothing. */
#define closefrom(low) (closefrom(low), 0)
EOF

# The stand-in of passkey notes what it was started with, reads the request and
# then does what the test wrote into "answer".  It runs with no environment,
# so its directory is written into it.
cat > "$out/fake/passkey" <<EOF || exit 2
#!/bin/sh
d="$out/fake"
EOF
cat >> "$out/fake/passkey" <<'EOF' || exit 2
PATH=/bin:/usr/bin
cat /proc/$$/environ > "$d/environ"
tr '\0' '\n' < /proc/$$/cmdline > "$d/cmdline"
ls /proc/self/fd > "$d/fds"
readlink /proc/$$/fd/2 > "$d/stderr"
grep -E '^Sig(Ign|Blk):' /proc/$$/status > "$d/signals"
pwd > "$d/cwd"
umask > "$d/umask"
cat > "$d/request"
. "$d/answer"
EOF
# The shell login starts: what it was given.
cat > "$out/fake/shell" <<EOF || exit 2
#!/bin/sh
echo "\$HOME \$USER" > "$out/fake/shell-ran"
exit 0
EOF
chmod 755 "$out/fake/passkey" "$out/fake/shell" || exit 2

objects=
build_object() {
	source=$1
	shift
	object=$out/$(echo "$source" | tr / -).o
	# shellcheck disable=SC2086
	${CC:-cc} $flags -I"$out/include" -include "$out/include/login-passkey-stand-ins.h" \
	    -DACCOUNT_SHADOW_PATH="\"$out/shadow\"" -DACCOUNT_SHADOW_LOCK="\"$out/shadow.lock\"" \
	    "$@" -c "$source.c" -o "$object" || fail_build
	objects="$objects $object"
}
build_object userland/base/login/passkey-check \
    -DLOGIN_PASSKEY_PROGRAM="\"$out/fake/passkey\"" -DLOGIN_PASSKEY_WAIT_MS=1500 -DLOGIN_PASSKEY_END_MS=300
build_object userland/base/login/main -Dmain=login_main
build_object userland/base/passwd/main -Dmain=passwd_main -Dreadpassphrase=test_readpassphrase
build_object userland/base/login/verify
build_object userland/base/common/account
build_object userland/base/passkey/request
# shellcheck disable=SC2086
${CC:-cc} $flags -DTEST_DIR="\"$out\"" tests/login-passkey-host-test.c $objects -o "$out/test" -lcrypt ||
	fail_build

if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test"; then
	echo "login-passkey-host-test.sh: PASS"
	exit 0
fi
echo "login-passkey-host-test.sh: FAIL"
exit 1
