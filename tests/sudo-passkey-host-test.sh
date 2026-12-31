#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree, the host
# tests of sudo --passkey: tests/sudo-passkey-host-test.c (the reading of
# passkey's answer, the run of passkey with the stand-in of
# tests/sudo-passkey-fake.c at a pseudo terminal, and passkey-fido2's look
# for a card just put on a reader) and tests/sudo-passkey-fido2-host-test.c
# (passkey-fido2's device helper with stand-in keys, readers and clock, and its
# reading of the requests).  The compiler is $CC, cc by default.  The last
# line is `sudo-passkey-host-test.sh: PASS` or `FAIL`; exits 2 if it cannot
# build.
#   sh tests/sudo-passkey-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/sudo-passkey-host}
mkdir -p "$out/include" "$out/fake" "$out/fido2" || exit 2
out=$(cd "$out" && pwd) || exit 2
TMPDIR=$out
export TMPDIR

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I."

cp include/libc/readpassphrase.h "$out/include/readpassphrase.h" || exit 2
cat > "$out/include/passkey-stand-ins.h" <<'EOF' || exit 2
#include <grp.h>
#include <stddef.h>
#include <syslog.h>
#include <unistd.h>
int test_setgroups(size_t, const gid_t *);
int test_setgid(gid_t);
int test_setuid(uid_t);
void test_syslog(int, const char *, ...);
void test_openlog(const char *, int, int);
void test_closelog(void);
#define setgroups(count, list) test_setgroups(count, list)
#define setgid(gid) test_setgid(gid)
#define setuid(uid) test_setuid(uid)
#define syslog test_syslog
#define openlog test_openlog
#define closelog test_closelog
/* zedBSD's closefrom says whether it could; the host's returns nothing. */
#define closefrom(low) (closefrom(low), 0)
EOF
# What the test sees of passkey.c alone, and may make fail.
cat > "$out/include/passkey-hooks.h" <<'EOF' || exit 2
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
pid_t test_fork(void);
pid_t test_waitpid(pid_t, int *, int);
int test_sigaction(int, const struct sigaction *, struct sigaction *);
ssize_t test_write(int, const void *, size_t);
int test_close(int);
#define fork() test_fork()
#define waitpid(child, status, options) test_waitpid(child, status, options)
#define sigaction(number, action, old) test_sigaction(number, action, old)
#define write(descriptor, bytes, count) test_write(descriptor, bytes, count)
#define close(descriptor) test_close(descriptor)
EOF

# The stand-in of passkey is built without the sanitizers: it reports what it was started with.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -DFAKE_DIR="\"$out/fake\"" \
    tests/sudo-passkey-fake.c -o "$out/fake/passkey" ||
	{ echo "sudo-passkey-host-test.sh: FAIL (build)"; exit 2; }

# The deadlines are short: enrolled 2 s, the key 3 s, the end after SIGTERM 0.5 s.
objects=
for source in userland/base/sudo/passkey userland/base/sudo/passkey-reply userland/base/sudo/authenticate \
    userland/base/sudo/record userland/base/common/account userland/base/login/verify \
    userland/base/passkey-fido2/tap userland/base/passkey/request src/libc/readpassphrase; do
	object=$out/$(echo "$source" | tr / -).o
	hooks=
	[ "$source" = userland/base/sudo/passkey ] && hooks="-include $out/include/passkey-hooks.h"
	# shellcheck disable=SC2086
	${CC:-cc} $flags -I"$out/include" -include "$out/include/passkey-stand-ins.h" $hooks \
	    -DSUDO_PASSKEY_PROGRAM="\"$out/fake/passkey\"" -DSUDO_PASSKEY_ENROLLED_MS=2000 \
	    -DSUDO_PASSKEY_KEY_MS=3000 -DSUDO_PASSKEY_END_MS=500 -c "$source.c" -o "$object" ||
		{ echo "sudo-passkey-host-test.sh: FAIL (build)"; exit 2; }
	objects="$objects $object"
done
# shellcheck disable=SC2086
${CC:-cc} $flags -I"$out/include" tests/sudo-passkey-host-test.c $objects -o "$out/test" -lcrypt ||
	{ echo "sudo-passkey-host-test.sh: FAIL (build)"; exit 2; }

# passkey-fido2: its helper and its main, the keys, the readers, the clock and the account the test's.
cat > "$out/include/fido2-stand-ins.h" <<'EOF' || exit 2
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <shadow.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
int test_poll(struct pollfd *, nfds_t, int);
int test_clock_gettime(clockid_t, struct timespec *);
int test_chroot(const char *);
int test_chdir(const char *);
int test_setgroups(size_t, const gid_t *);
int test_setgid(gid_t);
int test_setuid(uid_t);
uid_t test_getuid(void);
int test_getpwnam_r(const char *, struct passwd *, char *, size_t, struct passwd **);
int test_getspnam_r(const char *, struct spwd *, char *, size_t, struct spwd **);
int test_stat(const char *, struct stat *);
#define poll(waits, count, timeout) test_poll(waits, count, timeout)
#define clock_gettime(clock, time) test_clock_gettime(clock, time)
#define chroot(path) test_chroot(path)
#define chdir(path) test_chdir(path)
#define setgroups(count, list) test_setgroups(count, list)
#define setgid(gid) test_setgid(gid)
#define setuid(uid) test_setuid(uid)
#define getuid() test_getuid()
#define getpwnam_r test_getpwnam_r
#define getspnam_r test_getspnam_r
#define stat(path, status) test_stat(path, status)
EOF
objects=
for source in userland/base/passkey-fido2/helper userland/base/passkey-fido2/main userland/base/passkey-fido2/wire \
    userland/base/passkey-fido2/tap userland/base/passkey/record userland/base/passkey/request \
    userland/base/common/account userland/base/login/verify; do
	object=$out/fido2/$(echo "$source" | tr / -).o
	renamed=
	[ "$source" = userland/base/passkey-fido2/main ] && renamed=-Dmain=fido2_main
	# shellcheck disable=SC2086
	${CC:-cc} $flags $renamed -DPASSKEY_FILE="\"$out/fido2/passkey\"" -include "$out/include/fido2-stand-ins.h" \
	    -c "$source.c" -o "$object" ||
		{ echo "sudo-passkey-host-test.sh: FAIL (build)"; exit 2; }
	objects="$objects $object"
done
# shellcheck disable=SC2086
${CC:-cc} $flags tests/sudo-passkey-fido2-host-test.c $objects -o "$out/fido2/test" -lcrypt ||
	{ echo "sudo-passkey-host-test.sh: FAIL (build)"; exit 2; }
# shellcheck disable=SC2086
${CC:-cc} $flags tests/passkey-fido2-probe-pipe-host-test.c userland/base/passkey-fido2/device.c \
    userland/base/passkey-fido2/wire.c -o "$out/fido2/probe-pipe-test" ||
	{ echo "sudo-passkey-host-test.sh: FAIL (build)"; exit 2; }

failed=0
ASAN_OPTIONS=detect_leaks=0 timeout 200 "$out/test" "$out/fake" || failed=1

ASAN_OPTIONS=detect_leaks=0 timeout 200 "$out/fido2/test" "$out/fido2" || failed=1

ASAN_OPTIONS=detect_leaks=0 timeout 60 "$out/fido2/probe-pipe-test" || failed=1

if [ "$failed" != 0 ]; then
	echo "sudo-passkey-host-test.sh: FAIL"
	exit 1
fi
echo "sudo-passkey-host-test.sh: PASS"
