#!/bin/sh
# Builds and runs tests/remote-sftp-connect-host-test.c: the SFTP sign-in of
# Remote Files (userland/desktop/remotefiles/sftp-connect.c) against the
# host's /usr/sbin/sshd and an sshd built from zedBSD's sources, both on
# 127.0.0.1 with keys made for the test, once with the address and undefined
# behaviour sanitizers and once with the thread sanitizer.  The test programs
# start and stop the servers.  Nothing outside the output directory is read
# for keys or written.
#
#   sh tests/remote-sftp-connect-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-sftp-connect of the tree when it is not given.
# The crypto library is the host's OpenSSL 3.  The last line is
# "remote-sftp-connect: PASS" or "remote-sftp-connect: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-sftp-connect}
mkdir -p "$OUTDIR"
BASE=$(cd "$OUTDIR" && pwd -P)
OUT=$(mktemp -d "$BASE/run.XXXXXX")
chmod 700 "$OUT"
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}
SSH=$ROOT/userland/base/ssh
RF=$ROOT/userland/desktop/remotefiles

if [ ! -x /usr/sbin/sshd ] || [ ! -x /usr/bin/ssh-keygen ]; then
	echo "remote-sftp-connect: FAIL (no sshd on this host)"
	exit 1
fi

mkdir -p "$OUT/include/crypto" "$OUT/sshd-home"
for header in crypto evp rand; do
	echo "#include <openssl/$header.h>" > "$OUT/include/crypto/$header.h"
done

# The SSH parts the client and the test's sshd are built from.
modules=""
for file in "$SSH"/ssh-*.c; do
	case "$file" in
	*-main.c|*/ssh-client-*.c) ;;
	*) modules="$modules $file" ;;
	esac
done
client_modules="$modules $SSH/ssh-client-engine.c $SSH/sftp-client.c"

SSH_FLAGS="-std=c89 -O1 -g -Wall -Wextra -Werror -D_DEFAULT_SOURCE -I$ROOT -I$SSH -I$OUT/include"
RF_FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -pthread -I$ROOT -I$OUT/include"

# compile VARIANT FLAGS SOURCE...: one object per source.
compile() {
	variant=$1
	flags=$2
	shift 2
	mkdir -p "$OUT/$variant"
	for source in "$@"; do
		# shellcheck disable=SC2086
		"$CC" $flags -c "$source" -o "$OUT/$variant/$(basename "$source" .c).o"
	done
}

# The servers: zedBSD's sshd with the test's account, and its sftp-server.
# The session's look up and sshd-login.c's two checks are renamed so that
# remote-sshd-login.c gives them.
compile sshd "$SSH_FLAGS" $modules "$SSH"/sshd-*.c "$SSH/sftp-server-main.c"
"$CC" $SSH_FLAGS -Dsshd_password_ok=sshd_password_ok_real -Dsshd_account_allowed=sshd_account_allowed_real -c "$SSH/sshd-login.c" -o "$OUT/sshd/sshd-login.o"
"$CC" $SSH_FLAGS -Dgetpwnam_r=rf_test_getpwnam_r -c "$SSH/sshd-session.c" -o "$OUT/sshd/sshd-session.o"
"$CC" $SSH_FLAGS -c "$ROOT/userland/base/login/verify.c" -o "$OUT/sshd/verify.o"
"$CC" -std=c17 -O1 -g -Wall -Wextra -Werror -D_DEFAULT_SOURCE -I"$SSH" -I"$OUT/include" -DRF_TEST_HOME="\"$OUT/sshd-home\"" -c "$ROOT/tests/remote-sshd-login.c" -o "$OUT/sshd/remote-sshd-login.o"

objects=""
for object in "$OUT"/sshd/*.o; do
	case "$object" in
	*/sftp-server-main.o) ;;
	*) objects="$objects $object" ;;
	esac
done
# shellcheck disable=SC2086
"$CC" $objects -lcrypto -lcrypt -o "$OUT/sshd.bin"
server_modules=""
for file in $modules; do
	server_modules="$server_modules $OUT/sshd/$(basename "$file" .c).o"
done
# shellcheck disable=SC2086
"$CC" "$OUT/sshd/sftp-server-main.o" $server_modules -lcrypto -o "$OUT/sftp-server"

# The stalling sftp server: it tells its version and then nothing.
cat > "$OUT/stall.py" <<'PY'
import os, struct, sys

def read(size):
    held = b""
    while len(held) < size:
        piece = os.read(0, size - len(held))
        if not piece:
            sys.exit(0)
        held += piece
    return held

read(struct.unpack(">I", read(4))[0])
os.write(1, struct.pack(">IBI", 5, 2, 3))
while os.read(0, 65536):
    pass
PY
printf '#!/bin/sh\nexec /usr/bin/python3 -I %s/stall.py\n' "$OUT" > "$OUT/stall-sftp"
chmod 700 "$OUT/stall-sftp"

# The keys.  The passphrase goes to ssh-keygen through an askpass script, not
# through its command line.
/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$OUT/hostkey"
/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$OUT/otherkey"
/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$OUT/userkey"
/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$OUT/strangerkey"
printf '#!/bin/sh\necho rf-test-passphrase-9Lm\n' > "$OUT/askpass"
chmod 700 "$OUT/askpass"
SSH_ASKPASS="$OUT/askpass" SSH_ASKPASS_REQUIRE=force /usr/bin/ssh-keygen -q -t ed25519 -a 4 -f "$OUT/passkey" < /dev/null
cat "$OUT/userkey.pub" "$OUT/passkey.pub" > "$OUT/authorized"
/usr/bin/ssh-keygen -l -f "$OUT/hostkey.pub" | cut -d' ' -f2 > "$OUT/fingerprint"
printf 'GlobalKnownHostsFile /dev/null\n' > "$OUT/global_ssh_config"

# The test, built with each sanitizer.
build_test() {
	variant=$1
	sanitize=$2
	compile "$variant" "$SSH_FLAGS $sanitize" $client_modules
	compile "$variant" "$RF_FLAGS $sanitize -DRF_SFTP_GLOBAL_CONFIG=\"$OUT/global_ssh_config\"" \
		"$RF/link.c" "$RF/call.c" "$RF/sftp-session.c" "$RF/sftp-connect.c" "$ROOT/tests/remote-sftp-connect-host-test.c"
	# shellcheck disable=SC2086
	"$CC" $sanitize -pthread -Wl,--wrap=getaddrinfo "$OUT/$variant"/*.o -lcrypto -o "$OUT/test-$variant"
}
build_test asan "-fsanitize=address,undefined -fno-sanitize-recover=all"
build_test tsan "-fsanitize=thread"

failed=0
for variant in asan tsan; do
	mkdir -p "$OUT/run-$variant"
	for file in hostkey hostkey.pub otherkey.pub userkey userkey.pub passkey passkey.pub strangerkey authorized fingerprint sftp-server; do
		cp -p "$OUT/$file" "$OUT/run-$variant/$file"
	done
	cp -p "$OUT/sshd.bin" "$OUT/run-$variant/sshd"
	printf '#!/bin/sh\nexec /usr/bin/python3 -I %s/stall.py\n' "$OUT" > "$OUT/run-$variant/stall-sftp"
	chmod 600 "$OUT/run-$variant/hostkey" "$OUT/run-$variant/userkey" "$OUT/run-$variant/passkey" "$OUT/run-$variant/strangerkey"
	TSAN_OPTIONS=halt_on_error=1 timeout 600 "$OUT/test-$variant" "$OUT/run-$variant" > "$OUT/$variant.log" 2>&1 || failed=$((failed + 1))
	cat "$OUT/$variant.log"
done

# No secret may show in any log: the test's and the servers'.
if grep -r -l -e 'rf-test-password-7Qx' -e 'rf-test-passphrase-9Lm' --include='*.log' "$OUT"; then
	echo "FAIL: a secret is in a log"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "remote-sftp-connect: FAIL ($failed)"
	exit 1
fi
echo "remote-sftp-connect: PASS"
