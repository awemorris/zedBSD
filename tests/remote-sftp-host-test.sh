#!/bin/sh
# Builds and runs tests/remote-sftp-host-test.c: the SFTP backend of Remote
# Files (userland/desktop/remotefiles/sftp.c and sftp-write.c) against servers
# on 127.0.0.1, all of them the host's /usr/sbin/sshd with keys made for the
# test: with OpenSSH's sftp-server, with that server refusing its extensions,
# with zedBSD's own sftp-server, and with a scripted server that stalls and
# answers badly.  Once with the address and undefined behaviour sanitizers and
# once with the thread sanitizer.  The test program starts and stops the
# servers.  Nothing outside the output directory is read for keys or written.
#
#   sh tests/remote-sftp-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-sftp of the tree when it is not given.  The crypto
# library is the host's OpenSSL 3.  The last line is "remote-sftp: PASS" or
# "remote-sftp: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-sftp}
mkdir -p "$OUTDIR"
BASE=$(cd "$OUTDIR" && pwd -P)
OUT=$(mktemp -d "$BASE/run.XXXXXX")
chmod 700 "$OUT"
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}
SSH=$ROOT/userland/base/ssh
RF=$ROOT/userland/desktop/remotefiles
SERVER=/usr/lib/openssh/sftp-server

if [ ! -x /usr/sbin/sshd ] || [ ! -x /usr/bin/ssh-keygen ] || [ ! -x "$SERVER" ]; then
	echo "remote-sftp: FAIL (no sshd or sftp-server on this host)"
	exit 1
fi

mkdir -p "$OUT/include/crypto"
for header in crypto evp rand; do
	echo "#include <openssl/$header.h>" > "$OUT/include/crypto/$header.h"
done

# The SSH parts the client and zedBSD's sftp-server are built from.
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

# zedBSD's sftp-server, which keeps its /proc entries readable.
compile server "$SSH_FLAGS" $modules "$SSH/sftp-server-main.c"
# shellcheck disable=SC2086
"$CC" "$OUT"/server/*.o -lcrypto -o "$OUT/sftp-server"

# Each server program leaves its process number in a file, then becomes the
# server.  The files are sftp-pids.<name>.
wrapper() {
	printf '#!/bin/sh\necho $$ >> %s/sftp-pids.%s\nexec %s "$@"\n' "$OUT" "$1" "$2" > "$OUT/sftp-$1"
	chmod 700 "$OUT/sftp-$1"
}
wrapper openssh "$SERVER"
wrapper noext "$SERVER -P posix-rename,statvfs,fsync,limits"
wrapper own "$OUT/sftp-server"
wrapper kill "$SERVER"

# A server with a small file system mounted over its folder, and one with a
# read-only one, where the host lets a user mount in a namespace of its own.
mkdir -p "$OUT/probe"
if unshare -Urm mount -t tmpfs -o size=64k tmpfs "$OUT/probe" 2>/dev/null; then
	for variant in asan tsan; do
		mkdir -p "$OUT/run-$variant/full" "$OUT/run-$variant/rofs"
	done
	# The folder is chosen by the run's directory, told in FOLDERS.
	printf '#!/bin/sh\necho $$ >> %s/sftp-pids.full\nexec unshare -Urm sh -c '"'"'mount -t tmpfs -o size=64k,nr_inodes=16 tmpfs "$(cat %s/folders)/full" && exec %s'"'"'\n' "$OUT" "$OUT" "$SERVER" > "$OUT/sftp-full"
	printf '#!/bin/sh\necho $$ >> %s/sftp-pids.rofs\nexec unshare -Urm sh -c '"'"'folder="$(cat %s/folders)/rofs"; mount -t tmpfs -o size=64k tmpfs "$folder" && echo x > "$folder/f" && mount --options-mode ignore -o remount,ro "$folder" && exec %s'"'"'\n' "$OUT" "$OUT" "$SERVER" > "$OUT/sftp-rofs"
	chmod 700 "$OUT/sftp-full" "$OUT/sftp-rofs"
fi

# The scripted server: what it answers is chosen by the name asked for.
cat > "$OUT/fake.py" <<'PY'
import os, struct, sys, time

LOG = sys.argv[1]
SIZE = 100000
PATTERN = bytes(i % 251 for i in range(SIZE))
STALL = 1.5

def note(line):
    with open(LOG, "a") as log:
        log.write(line + "\n")

def read(size):
    held = b""
    while len(held) < size:
        piece = os.read(0, size - len(held))
        if not piece:
            sys.exit(0)
        held += piece
    return held

def send(kind, payload):
    body = struct.pack(">B", kind) + payload
    os.write(1, struct.pack(">I", len(body)) + body)

def string(text):
    return struct.pack(">I", len(text)) + text

def status(number, code, message=b"refused"):
    send(101, struct.pack(">II", number, code) + string(message) + string(b""))

def attributes(size, mode):
    flags = 0
    fields = b""
    if size is not None:
        flags |= 1
        fields += struct.pack(">Q", size)
    if mode is not None:
        flags |= 4
        fields += struct.pack(">I", mode)
    return struct.pack(">I", flags) + fields

def names(number, entries):
    payload = struct.pack(">II", number, len(entries))
    for name, mode in entries:
        payload += string(name) + string(name) + attributes(10, mode)
    send(104, payload)

handles = {}
looked = set()
listed = {}
count = 0
read(struct.unpack(">I", read(4))[0])
send(2, struct.pack(">I", 3))
while True:
    body = read(struct.unpack(">I", read(4))[0])
    kind, number = body[0], struct.unpack(">I", body[1:5])[0]
    rest = body[5:]
    length = struct.unpack(">I", rest[:4])[0]
    text = rest[4:4 + length]
    rest = rest[4 + length:]
    name = text.decode("latin-1").rsplit("/", 1)[-1]
    if kind == 16:  # REALPATH
        names(number, [(text, 0o40755)])
    elif kind in (7, 17):  # LSTAT, STAT
        link = kind == 7
        if name == "lstat-cut":
            sys.exit(0)
        if name == "stall-lstat":
            time.sleep(STALL)
        if name == "rename-hidden":
            status(number, 3, b"not for you to see")
        elif name == "race-dir":
            send(105, struct.pack(">I", number) + attributes(0, 0o40755 if link else 0o100644))
        elif name in ("fake", "") or name.startswith("dir-") or name in ("names", "stall-opendir", "stall-readdir"):
            send(105, struct.pack(">I", number) + attributes(0, 0o40755))
        elif name == "err-utf8":
            status(number, 4, b"bad \xff\x01 \xc3\xa9 end")
        elif name == "noperm":
            send(105, struct.pack(">I", number) + attributes(5, None))
        elif name == "badattr":
            send(105, struct.pack(">II", number, 0x40))
        elif name == "garbage":
            send(102, struct.pack(">I", number) + string(b"h"))
        elif name == "loop" and not link:
            status(number, 4)
        elif name == "dangling" and not link:
            status(number, 2)
        elif name in ("loop", "dangling"):
            send(105, struct.pack(">I", number) + attributes(3, 0o120777))
        elif name == "missing":
            status(number, 2)
        else:
            send(105, struct.pack(">I", number) + attributes(SIZE, 0o100644))
    elif kind in (3, 11):  # OPEN, OPENDIR
        if name in ("notdir", "race-dir", "plain-fail"):
            status(number, 4)
            continue
        if (kind == 3 and name == "stall-open") or (kind == 11 and name == "stall-opendir"):
            time.sleep(STALL)
        count += 1
        handle = ("h%d" % count).encode()
        handles[handle] = name
        note("open " + handle.decode())
        send(102, struct.pack(">I", number) + string(handle))
    elif kind == 18:  # RENAME: takes a name that is there over, and says it went well.
        length = struct.unpack(">I", rest[:4])[0]
        target = rest[4:4 + length].decode("latin-1").rsplit("/", 1)[-1]
        note("rename " + name + " " + target)
        status(number, 0)
    elif kind == 6:  # WRITE
        name = handles.get(text, "")
        if name == "w-cut":
            sys.exit(0)
        status(number, 4 if name == "w-fail" else 0, b"cannot write")
    elif kind == 4:  # CLOSE
        note("close " + text.decode())
        handles.pop(text, None)
        status(number, 0)
    elif kind == 12:  # READDIR
        name = handles.get(text, "")
        if name == "stall-readdir":
            time.sleep(STALL)
        if name == "dir-fail" and listed.get(text):
            status(number, 3, b"no more for you")
        elif listed.get(text):
            status(number, 1)
        elif name == "dir-short":
            listed[text] = True
            send(104, struct.pack(">II", number, 3) + string(b"one") + string(b"one") + attributes(1, 0o100644))
        else:
            listed[text] = True
            names(number, [(b".", 0o40755), (b"..", 0o40755), (b"", 0o100644), (b"a/b", 0o100644), (b"ok", 0o100644)])
    elif kind == 8:  # FSTAT
        name = handles.get(text, "")
        if name == "fstatfail" or (name == "closefstat" and text in looked):
            status(number, 4, b"cannot look")
        else:
            looked.add(text)
            send(105, struct.pack(">I", number) + attributes(SIZE, 0o100644))
    elif kind == 5:  # READ
        name = handles.get(text, "")
        offset, want = struct.unpack(">QI", rest[:12])
        if name == "stall-read":
            time.sleep(STALL)
        if name == "cut" and offset > 0:
            sys.exit(0)
        if name == "readfail":
            status(number, 4, b"the disk is on fire")
            continue
        if name == "empty":
            send(103, struct.pack(">I", number) + string(b""))
            continue
        if name == "short":
            want = min(want, 1000)
        piece = PATTERN[offset:offset + want]
        if not piece:
            status(number, 1)
        else:
            send(103, struct.pack(">I", number) + string(piece))
    else:
        status(number, 8)
PY
printf '#!/bin/sh\nexec /usr/bin/python3 -I %s/fake.py %s/fake.log\n' "$OUT" "$OUT" > "$OUT/sftp-fake"
chmod 700 "$OUT/sftp-fake"

# The keys.
/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$OUT/hostkey"
/usr/bin/ssh-keygen -q -t ed25519 -N '' -f "$OUT/userkey"
cp "$OUT/userkey.pub" "$OUT/authorized"
printf 'GlobalKnownHostsFile /dev/null\n' > "$OUT/global_ssh_config"

# The list of the protocols has the SMB backend too, so the test program links
# it with libntlm, libsmbclient and the primitives of the tree's libcrypto they
# use; those primitives do not clash with the host's OpenSSL.
list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$ROOT/$1" | grep -o 'userland/[^ \\]*\.c'
}
SMB_SOURCES=""
for source in $(list userland/base/libntlm/sources.mk LIBNTLM_SOURCES) \
	$(list userland/base/libsmbclient/sources.mk LIBSMBCLIENT_SOURCES); do
	SMB_SOURCES="$SMB_SOURCES $ROOT/$source"
done
CRYC_SOURCES=""
for source in $(list userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES | grep /cryc-) \
	$(list userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES); do
	CRYC_SOURCES="$CRYC_SOURCES $ROOT/$source"
done

# The test, built with each sanitizer.
build_test() {
	variant=$1
	sanitize=$2
	compile "$variant" "$SSH_FLAGS $sanitize" $client_modules
	compile "$variant" "-std=gnu11 -O2 -g -w -D_GNU_SOURCE $sanitize -I$ROOT/userland/base/libcrypto" $CRYC_SOURCES
	compile "$variant" "$RF_FLAGS $sanitize" $SMB_SOURCES
	compile "$variant" "$RF_FLAGS $sanitize -DRF_SFTP_GLOBAL_CONFIG=\"$OUT/global_ssh_config\"" \
		"$RF/link.c" "$RF/call.c" "$RF/sftp-session.c" "$RF/sftp-connect.c" "$RF/sftp-request.c" "$RF/sftp.c" "$RF/sftp-write.c" "$RF/backends.c" \
		"$RF/smb-link.c" "$RF/smb-connect.c" "$RF/smb.c" "$RF/smb-read.c" "$RF/smb-write.c" "$RF/smb-browse.c" \
		"$ROOT/tests/remote-backend-check.c" "$ROOT/tests/remote-sftp-host-test.c"
	# shellcheck disable=SC2086
	"$CC" $sanitize -pthread "$OUT/$variant"/*.o -lcrypto -o "$OUT/test-$variant"
}
build_test asan "-fsanitize=address,undefined -fno-sanitize-recover=all"
build_test tsan "-fsanitize=thread"

failed=0
for variant in asan tsan; do
	mkdir -p "$OUT/run-$variant"
	for file in hostkey hostkey.pub userkey authorized; do
		cp -p "$OUT/$file" "$OUT/run-$variant/$file"
	done
	chmod 600 "$OUT/run-$variant/hostkey" "$OUT/run-$variant/userkey"
	: > "$OUT/fake.log"
	echo "$OUT/run-$variant" > "$OUT/folders"
	TSAN_OPTIONS=halt_on_error=1 timeout 900 "$OUT/test-$variant" "$OUT/run-$variant" "$OUT" > "$OUT/$variant.log" 2>&1 || failed=$((failed + 1))
	cat "$OUT/$variant.log"
done

# The folder nobody may read is made readable again, so that the tree can be
# removed with the rest of the build.
for variant in asan tsan; do
	if [ -d "$OUT/run-$variant/files/noread" ]; then
		chmod 700 "$OUT/run-$variant/files/noread"
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "remote-sftp: FAIL ($failed)"
	exit 1
fi
echo "remote-sftp: PASS"
