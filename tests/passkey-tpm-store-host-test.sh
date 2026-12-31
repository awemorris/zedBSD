#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree,
# tests/passkey-tpm-store-host-test.c: the reading side of passkey-tpm's
# userland/base/passkey-tpm/store.c (the account, its line of /etc/passkey and
# the file), with the stand-ins of tests/passkey-tpm-host.{h,c} and
# libpasskey's cryptography on the host's OpenSSL.  The accounts and the file
# are a new directory's own; no file of the host's accounts is read.  The
# compiler is $CC, cc by default.  The last line is
# `passkey-tpm-store-host-test.sh: PASS` or `FAIL`; exits 2 if it cannot build.
#   sh tests/passkey-tpm-store-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
top=$(pwd)
out=${1:-build/tmp/passkey-tpm-store-host}
mkdir -p "$out/shim/crypto" "$out/obj" || exit 2
dir=$(mktemp -d "$top/$out/run.XXXXXX") || exit 2

# crypto-openssl.c includes <crypto/*.h>; on the host they are OpenSSL's own.
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$out/shim/crypto/$header.h" || exit 2
done

# Compiles one source with the test's directory and files in it.
compile() {
	${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I. -I"$out/shim" \
		-DTPM_TEST_DIR="\"$dir\"" \
		-DPASSKEY_FILE="\"$dir/passkey\"" \
		-DACCOUNT_SHADOW_LOCK="\"$dir/shadow.lock\"" \
		"$@"
}

build() {
	# The sources under test get the stand-ins.
	objects=
	for source in \
		userland/base/passkey-tpm/store.c \
		userland/base/passkey-tpm/wire.c \
		userland/base/passkey-fido2/wire.c \
		userland/base/passkey/record.c \
		userland/base/passkey/request.c \
		userland/base/common/account.c \
		userland/base/login/verify.c \
		userland/base/libsecurity/tpm2-codec.c \
		userland/base/libsecurity/tpm2-template.c \
		userland/base/libpasskey/crypto-openssl.c; do
		object="$out/obj/$(printf '%s' "$source" | tr / -).o"
		compile -include tests/passkey-tpm-host.h -c "$source" -o "$object" || return 1
		objects="$objects $object"
	done

	# The test and the stand-ins themselves keep the host's calls.
	for source in tests/passkey-tpm-store-host-test.c tests/passkey-tpm-host.c; do
		object="$out/obj/$(printf '%s' "$source" | tr / -).o"
		compile -c "$source" -o "$object" || return 1
		objects="$objects $object"
	done

	${CC:-cc} -fsanitize=address,undefined $objects -o "$out/test" -lcrypto -lcrypt
}

build || { echo "passkey-tpm-store-host-test.sh: FAIL (build)"; exit 2; }

if timeout 120 "$out/test"; then
	echo "passkey-tpm-store-host-test.sh: PASS"
else
	echo "passkey-tpm-store-host-test.sh: FAIL"
	exit 1
fi
