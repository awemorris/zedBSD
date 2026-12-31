#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree,
# tests/passkey-tpm-wire-host-test.c: passkey-tpm's pure parts
# (userland/base/passkey-tpm/wire.c) and its requests in passkey's parser, with
# libpasskey's cryptography on the host's OpenSSL.  No file and no chip is
# used.  The compiler is $CC, cc by default.  The last line is
# `passkey-tpm-wire-host-test.sh: PASS` or `FAIL`; exits 2 if it cannot build.
#   sh tests/passkey-tpm-wire-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
out=${1:-build/tmp/passkey-tpm-wire-host}
mkdir -p "$out/shim/crypto" || exit 2

# crypto-openssl.c includes <crypto/*.h>; on the host they are OpenSSL's own.
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$out/shim/crypto/$header.h" || exit 2
done

${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -I"$out/shim" \
	tests/passkey-tpm-wire-host-test.c \
	userland/base/passkey-tpm/wire.c \
	userland/base/passkey-fido2/wire.c \
	userland/base/passkey/record.c \
	userland/base/passkey/request.c \
	userland/base/libsecurity/tpm2-codec.c \
	userland/base/libsecurity/tpm2-template.c \
	userland/base/libpasskey/crypto-openssl.c \
	-o "$out/test" -lcrypto ||
	{ echo "passkey-tpm-wire-host-test.sh: FAIL (build)"; exit 2; }

if timeout 120 "$out/test"; then
	echo "passkey-tpm-wire-host-test.sh: PASS"
else
	echo "passkey-tpm-wire-host-test.sh: FAIL"
	exit 1
fi
