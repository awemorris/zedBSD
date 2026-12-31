#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree, the whole of
# /usr/libexec/passkey-tpm signing in and making a line
# (userland/base/passkey-tpm), run as a program with the stand-ins of
# tests/passkey-tpm-host.{h,c} against the false chip
# tests/passkey-tpm-chip.py, reached through tests/passkey-tpm-node.c.
# No chip and no device is used; the accounts and /etc/passkey are files of a
# new directory of its own.  It needs /usr/bin/python3 with the cryptography
# package.  The compiler is $CC, cc by default.  The last line is
# `passkey-tpm-host-test.sh: PASS` or `FAIL`; exits 2 if it cannot build.
#   sh tests/passkey-tpm-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
out=${1:-build/tmp/passkey-tpm-host}
mkdir -p "$out/shim/crypto" "$out/obj" || exit 2

# The test's files and its socket, in a directory of a new name for each run.
dir=$(mktemp -d "$out/run.XXXXXX") || exit 2

# crypto-openssl.c includes <crypto/*.h>; on the host they are OpenSSL's own.
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$out/shim/crypto/$header.h" || exit 2
done

# Compiles one source with the test's directory, files and socket in it.
compile() {
	${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I. -I"$out/shim" \
		-DTPM_TEST_DIR="\"$dir\"" \
		-DTPM_TEST_SOCKET="\"$dir/chip\"" \
		-DPASSKEY_FILE="\"$dir/passkey\"" \
		-DACCOUNT_SHADOW_LOCK="\"$dir/shadow.lock\"" \
		"$@"
}

build() {
	# The sources under test get the stand-ins.
	objects=
	for source in \
		userland/base/passkey-tpm/*.c \
		userland/base/passkey-fido2/wire.c \
		userland/base/passkey/record.c \
		userland/base/passkey/request.c \
		userland/base/common/account.c \
		userland/base/login/verify.c \
		userland/base/libsecurity/tpm2-codec.c \
		userland/base/libsecurity/tpm2-key.c \
		userland/base/libsecurity/tpm2-session.c \
		userland/base/libsecurity/tpm2-template.c \
		userland/base/libpasskey/crypto-openssl.c; do
		object="$out/obj/$(printf '%s' "$source" | tr / -).o"
		compile -include tests/passkey-tpm-host.h -c "$source" -o "$object" || return 1
		objects="$objects $object"
	done

	# The stand-ins themselves keep the host's calls.
	for source in tests/passkey-tpm-host.c tests/passkey-tpm-node.c; do
		object="$out/obj/$(printf '%s' "$source" | tr / -).o"
		compile -c "$source" -o "$object" || return 1
		objects="$objects $object"
	done

	${CC:-cc} -fsanitize=address,undefined $objects -o "$out/test" -lcrypto -lcrypt
}

build || { echo "passkey-tpm-host-test.sh: FAIL (build)"; exit 2; }

# The program closes its standard error, so the sanitizers report into files of the test's directory.
if ASAN_OPTIONS=detect_leaks=0:exitcode=99:log_path=$dir/sanitizer \
	UBSAN_OPTIONS=exitcode=99:log_path=$dir/sanitizer \
	timeout 300 /usr/bin/python3 -I -B tests/passkey-tpm-host-test.py "$out/test" "$dir"; then
	echo "passkey-tpm-host-test.sh: PASS"
else
	echo "passkey-tpm-host-test.sh: FAIL"
	exit 1
fi
