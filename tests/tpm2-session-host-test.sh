#!/bin/sh
# Builds and runs, under ASan and UBSan from the top of the tree,
# tests/tpm2-session-host-test.c: the session with a chip and its parent key
# (userland/base/libsecurity), with libpasskey's cryptography on the host's
# OpenSSL, against the false chip tests/tpm2-session-fake.py.  No chip is
# used.  It needs /usr/bin/python3 with the cryptography package.  The
# compiler is $CC, cc by default.  The last line is
# `tpm2-session-host-test.sh: PASS` or `FAIL`; exits 2 if it cannot build.
#   sh tests/tpm2-session-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
out=${1:-build/tmp/tpm2-session-host}
mkdir -p "$out/shim/crypto" || exit 2

# crypto-openssl.c includes <crypto/*.h>; on the host they are OpenSSL's own.
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$out/shim/crypto/$header.h" || exit 2
done

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -I"$out/shim" \
	tests/tpm2-session-host-test.c \
	userland/base/libsecurity/tpm2-codec.c \
	userland/base/libsecurity/tpm2-key.c \
	userland/base/libsecurity/tpm2-session.c \
	userland/base/libsecurity/tpm2-template.c \
	userland/base/libpasskey/crypto-openssl.c \
	-o "$out/test" -lcrypto ||
	{ echo "tpm2-session-host-test.sh: FAIL (build)"; exit 2; }

if timeout 120 "$out/test" tests/tpm2-session-fake.py; then
	echo "tpm2-session-host-test.sh: PASS"
else
	echo "tpm2-session-host-test.sh: FAIL"
	exit 1
fi
