#!/bin/sh
# Builds tests/tpm2-codec-host-test.c against libsecurity's codec and
# templates and libpasskey's cryptography (on the host's OpenSSL) under ASan
# and UBSan, from the top of the tree, and runs it: the bounded writer and
# reader, the headers, the response codes, the two templates, public parts
# and signatures, every response cut short.  No chip is used.  Last line:
# PASS or FAIL.
#   sh tests/tpm2-codec-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
work=${1:-${TMPDIR:-build/tmp}/tpm2-codec}
mkdir -p "$work/shim/crypto"
# The tree's <crypto/*.h> names, pointed at the host's OpenSSL.
for header in core_names crypto evp hmac kdf params rand; do
	printf '#include <openssl/%s.h>\n' "$header" > "$work/shim/crypto/$header.h"
done
${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$root" -I"$work/shim" \
    tests/tpm2-codec-host-test.c \
    userland/base/libsecurity/tpm2-codec.c \
    userland/base/libsecurity/tpm2-template.c \
    userland/base/libpasskey/crypto-openssl.c \
    -o "$work/test" -lcrypto ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$work/test"
