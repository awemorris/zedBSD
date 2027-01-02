#!/bin/sh
# Mutation check of tests/cloud-onedrive-host-test.c.
#
#   sh tests/cloud-onedrive-host-test-mutations.sh [WORKDIR]
#
# Each mutation introduces one defect into onedrive.c or libonline sync;
# the test suite must FAIL for every mutation.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/cloud-onedrive-mut}
CC=${CC:-cc}
survived=0
n=0

. "$ROOT/tests/online-fake.sh"
trap online_fake_stop_all EXIT

mkdir -p "$WORK/shim/crypto" "$WORK/shim/ssl"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$WORK/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$WORK/shim/ssl/ssl.h"

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
CLOUD="$ROOT/userland/desktop/cloudsync"
COMMON_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O2 -Wall -Wextra -I$ROOT/apps/keiland/include -I$WORK/shim"

sh "$ROOT/tests/accountd-fake.sh" "$WORK" > "$WORK/fake-build.log"
"$CC" $COMMON_FLAGS -I"$ROOT" -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$WORK/platform-posix.o"
"$CC" $COMMON_FLAGS -I"$ROOT" -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$WORK/connection.o"

mutate() {
	id=$1
	file_rel=$2
	expr=$3
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/userland/desktop/cloudsync" "$dir/userland/desktop/libonline" "$dir/tests" "$dir/run/certs" "$dir/run/work"
	cp "$CLOUD/"*.h "$CLOUD/"*.c "$dir/userland/desktop/cloudsync/"
	cp "$ONLINE/"*.h "$ONLINE/"*.c "$dir/userland/desktop/libonline/"
	cp "$ROOT/tests/cloud-onedrive-host-test.c" "$dir/tests/"
	target=$dir/$file_rel
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/$file_rel" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! "$CC" $COMMON_FLAGS -pthread \
	    -I"$dir" -I"$ROOT" \
	    "$dir/tests/cloud-onedrive-host-test.c" \
	    "$dir/userland/desktop/cloudsync/onedrive.c" \
	    "$dir/userland/desktop/cloudsync/onedrive-write.c" \
	    "$dir/userland/desktop/cloudsync/upload.c" \
	    "$dir/userland/desktop/cloudsync/account.c" \
	    "$dir/userland/desktop/cloudsync/engine.c" \
	    "$dir/userland/desktop/cloudsync/store.c" \
	    "$dir/userland/desktop/cloudsync/tree.c" \
	    "$dir/userland/desktop/cloudsync/arena.c" \
	    "$dir/userland/desktop/cloudsync/order.c" \
	    "$dir/userland/desktop/cloudsync/item.c" \
	    "$dir/userland/desktop/cloudsync/ranges.c" \
	    "$dir/userland/desktop/cloudsync/hash.c" \
	    "$dir/userland/desktop/cloudsync/names.c" \
	    "$dir/userland/desktop/libonline/db.c" \
	    "$dir/userland/desktop/libonline/json.c" \
	    "$dir/userland/desktop/libonline/words.c" \
	    "$dir/userland/desktop/libonline/stall.c" \
	    "$dir/userland/desktop/libonline/detail.c" \
	    "$dir/userland/desktop/libonline/sync-core.c" \
	    "$dir/userland/desktop/libonline/sync.c" \
	    "$dir/userland/desktop/libonline/queue.c" \
	    "$dir/userland/desktop/libonline/queue-run.c" \
	    "$dir/userland/desktop/libonline/tls.c" \
	    "$dir/userland/desktop/libonline/http.c" \
	    "$dir/userland/desktop/libonline/accounts.c" \
	    "$dir/userland/desktop/libonline/session.c" \
	    "$ROOT/userland/desktop/mediastorage/json.c" \
	    "$KEILAND/online-account/online-account.c" "$WORK/connection.o" \
	    "$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	    "$ROOT/userland/desktop/accountd/protocol.c" "$WORK/platform-posix.o" \
	    -o "$dir/test" -lssl -lcrypto >"$dir/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		cat "$dir/build.log"
		survived=$((survived + 1))
		return
	fi

	online_fake_certs "$dir/run/certs"
	printf '{"items":[]}\n' > "$dir/run/data.json"
	printf '11111111111111111111111111111111\t1\t4\t0\tuser@example.com\tOneDriveUser\tOD_TOK_SECRET_SENTINEL_91\t3600\n' > "$dir/run/accounts.txt"
	online_fake_start_accountd "$WORK/accountd-fake" "$dir/run/acct.sock" "$dir/run/accounts.txt"
	online_fake_start_server "$ROOT" "$dir/run/certs/server.pem" "$dir/run/certs/server.key" \
		"$dir/run/svc.port" "$dir/run/svc.ctrl" "graph_drive" "$dir/run/data.json"
	svc_p=$(online_fake_wait_file "$dir/run/svc.port")
	ctrl_p=$(online_fake_wait_file "$dir/run/svc.ctrl")

	if timeout 120 env KL_ACCOUNTD_SOCKET="$dir/run/acct.sock" \
	    "$dir/test" "$dir/run/work" "$dir/run/certs/ca.pem" "$svc_p" "$ctrl_p" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
	online_fake_stop_all
}

# M1: On 410 (OL_MARK_GONE), forget existing items before starting FULL resync.
mutate M1 'userland/desktop/libonline/sync.c' 's/mark\.retry_at = 0;\n\t\t\terror = sync_commit_mark_only\(db, mark_key, &mark\);/mark.retry_at = 0; (void)ol_sync_forget(db, stream); error = sync_commit_mark_only(db, mark_key, &mark);/'

# M2: Treat package items as folders instead of CL_DOCUMENT.
mutate M2 'userland/desktop/cloudsync/onedrive.c' 's/if \(pkg_val != NULL\) \{\n\t\tparsed\.kind = CL_DOCUMENT;/if (pkg_val != NULL) { parsed.kind = CL_FOLDER;/'

# M3: Skip unknown-facet items as invalid instead of showing them as CL_DOCUMENT.
mutate M3 'userland/desktop/cloudsync/onedrive.c' 's/\} else \{\n\t\tparsed\.kind = CL_DOCUMENT;\n\t\tchosen_url = onedrive_pick_web_url\(ol_json_text\(obj, "webUrl"\), NULL\);/} else { cl_item_clear(&parsed); *invalid_out = 1; return 0; } if (0) {/'

# M4: Clear OL_CALL_PLAIN on downloadUrl reads so Authorization is attached.
mutate M4 'userland/desktop/cloudsync/onedrive.c' 's/call\.flags = OL_CALL_PLAIN;/call.flags = 0U;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
