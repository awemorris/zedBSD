#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree,
# tests/passkey-tpm-helper-host-test.c: passkey-tpm's helper process
# (userland/base/passkey-tpm/helper.c), with the sandbox's privileged calls,
# pipe() and fork() replaced by the test's own through a header given to
# helper.c alone.  The helper runs no chip: the test's tpm_chip_run() stands
# for it.  The compiler is $CC, cc by default.  The last line is
# `passkey-tpm-helper-host-test.sh: PASS` or `FAIL`; exits 2 if it cannot
# build.
#   sh tests/passkey-tpm-helper-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
out=${1:-build/tmp/passkey-tpm-helper-host}
mkdir -p "$out/shim/crypto" "$out/include" || exit 2

# crypto-openssl.c includes <crypto/*.h>; on the host they are OpenSSL's own.
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$out/shim/crypto/$header.h" || exit 2
done

# What helper.c alone sees in the place of the calls that need root, and of the ones the test makes fail.
cat > "$out/include/helper-stand-ins.h" <<'HEADER' || exit 2
#include <grp.h>
#include <pwd.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
int test_chroot(const char *);
int test_chdir(const char *);
int test_setgroups(size_t, const gid_t *);
int test_setgid(gid_t);
int test_setuid(uid_t);
int test_getpwnam_r(const char *, struct passwd *, char *, size_t, struct passwd **);
int test_mlock(const void *, size_t);
int test_pipe(int *);
pid_t test_fork(void);
#define chroot(path) test_chroot(path)
#define chdir(path) test_chdir(path)
#define setgroups(count, list) test_setgroups(count, list)
#define setgid(gid) test_setgid(gid)
#define setuid(uid) test_setuid(uid)
#define getpwnam_r test_getpwnam_r
#define mlock(address, size) test_mlock(address, size)
#define pipe(descriptors) test_pipe(descriptors)
#define fork() test_fork()
HEADER

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I$out/shim"

# shellcheck disable=SC2086
${CC:-cc} $flags -include "$out/include/helper-stand-ins.h" -c userland/base/passkey-tpm/helper.c -o "$out/helper.o" ||
	{ echo "passkey-tpm-helper-host-test.sh: FAIL (build)"; exit 2; }
# shellcheck disable=SC2086
${CC:-cc} $flags \
	tests/passkey-tpm-helper-host-test.c \
	"$out/helper.o" \
	userland/base/passkey-tpm/wire.c \
	userland/base/passkey-fido2/wire.c \
	userland/base/passkey/record.c \
	userland/base/passkey/request.c \
	userland/base/libsecurity/tpm2-codec.c \
	userland/base/libsecurity/tpm2-template.c \
	userland/base/libpasskey/crypto-openssl.c \
	-o "$out/test" -lcrypto ||
	{ echo "passkey-tpm-helper-host-test.sh: FAIL (build)"; exit 2; }

if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test"; then
	echo "passkey-tpm-helper-host-test.sh: PASS"
else
	echo "passkey-tpm-helper-host-test.sh: FAIL"
	exit 1
fi
