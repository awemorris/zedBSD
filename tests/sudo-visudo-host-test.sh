#!/bin/sh
# Builds and runs tests/sudo-visudo-host-test.c (visudo) under ASan and UBSan,
# from the top of the tree.  The compiler is $CC, cc by default.
# The last line is `sudo-visudo-host-test: PASS` or `FAIL`; exits 2 if it cannot
# build.
#   sh tests/sudo-visudo-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/sudo-visudo-host}
mkdir -p "$out/work" || exit 2
TMPDIR=$(cd "$out" && pwd) || exit 2
export TMPDIR

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I."

# The file of rules, its owner and group, /run/sudo and the default editor are
# the test's.
cat > "$out/visudo-stand-ins.h" <<'EOT' || exit 2
#include <sys/types.h>
#include <syslog.h>
extern const char *sudo_test_sudoers;
extern const char *sudo_test_memory;
extern char *sudo_test_editor;
extern uid_t sudo_test_owner;
extern gid_t sudo_test_group;
#define syslog(...) ((void)0)
EOT
# visudo.c's lock goes through the test, which can move the file just before it.
cat > "$out/visudo-lock.h" <<'EOT' || exit 2
#include <sys/file.h>
int sudo_test_flock(int, int);
#define flock(descriptor, operation) sudo_test_flock(descriptor, operation)
EOT
defines="-DSUDOERS_PATH=sudo_test_sudoers -DSUDOERS_OWNER=sudo_test_owner -DSUDOERS_GROUP=sudo_test_group
    -DREMEMBER_DIRECTORY=sudo_test_memory -DREMEMBER_OWNER=sudo_test_owner -DVISUDO_DEFAULT_EDITOR=sudo_test_editor"
objects=
for source in visudo remember sudoers-read sudoers-parse; do
	object=$out/$source.o
	only=
	[ "$source" = visudo ] && only="-Dmain=visudo_main -include $out/visudo-lock.h"
	# shellcheck disable=SC2086
	${CC:-cc} $flags $defines -include "$out/visudo-stand-ins.h" $only -c "userland/base/sudo/$source.c" -o "$object" ||
		{ echo "sudo-visudo-host-test: FAIL (build)"; exit 2; }
	objects="$objects $object"
done
# shellcheck disable=SC2086
${CC:-cc} $flags tests/sudo-visudo-host-test.c $objects -o "$out/test" ||
	{ echo "sudo-visudo-host-test: FAIL (build)"; exit 2; }
ASAN_OPTIONS=detect_leaks=0:exitcode=99 timeout 300 "$out/test" "$TMPDIR/work" || { echo "sudo-visudo-host-test: FAIL"; exit 1; }
