#!/bin/sh
# Mutation check of tests/cloud-gdrive-host-test.c.
#
#   sh tests/cloud-gdrive-host-test-mutations.sh [WORKDIR]
#
# Each mutation introduces one defect into gdrive.c or tree.c;
# the test must FAIL for each mutation.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/cloud-gdrive-mut}
CC=${CC:-cc}
survived=0
n=0

mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd -P)
export TMPDIR="$WORK"

. "$ROOT/tests/online-fake.sh"
trap online_fake_stop_all EXIT

sh "$ROOT/tests/accountd-fake.sh" "$WORK" > "$WORK/fake-build.log"

mkdir -p "$WORK/shim/crypto" "$WORK/shim/ssl"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$WORK/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$WORK/shim/ssl/ssl.h"

RUN="$WORK/srv"
mkdir -p "$ROOT/build/tmp"
SOCKDIR=$(mktemp -d "$ROOT/build/tmp/gm.XXXXXX")
mkdir -p "$RUN/certs"
online_fake_certs "$RUN/certs"

printf '11111111111111111111111111111111\t3\t7\t0\tADDR_SENTINEL_GD@example.com\tGDUser\tTOK_SENTINEL_GD99\t3600\n' > "$RUN/accounts.txt"
online_fake_start_accountd "$WORK/accountd-fake" "$SOCKDIR/acct.sock" "$RUN/accounts.txt"
export KL_ACCOUNTD_SOCKET="$SOCKDIR/acct.sock"

cat > "$RUN/data.json" <<'EOF'
{"root_id":"0AR","items":[]}
EOF

online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/main.port" "$RUN/main.ctrl" "gdrive" "$RUN/data.json"
MAIN_PORT=$(online_fake_wait_file "$RUN/main.port")
MAIN_CTRL=$(online_fake_wait_file "$RUN/main.ctrl")

online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/other.port" "$RUN/other.ctrl" "gdrive" "$RUN/data.json"
OTHER_PORT=$(online_fake_wait_file "$RUN/other.port")
OTHER_CTRL=$(online_fake_wait_file "$RUN/other.ctrl")

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
COMMON_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -I$ROOT/apps/keiland/include -I$WORK/shim"

"$CC" $COMMON_FLAGS -I"$ROOT" -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$WORK/platform-posix.o"
"$CC" $COMMON_FLAGS -I"$ROOT" -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$WORK/connection.o"

mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/userland/desktop/cloudsync" "$dir/tests" "$dir/run"
	cp "$ROOT/userland/desktop/cloudsync/"*.h "$ROOT/userland/desktop/cloudsync/"*.c "$dir/userland/desktop/cloudsync/"
	cp "$ROOT/tests/cloud-gdrive-host-test.c" "$dir/tests/"
	target=$dir/userland/desktop/cloudsync/$file
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/userland/desktop/cloudsync/$file" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! "$CC" $COMMON_FLAGS -pthread -I"$dir" -I"$ROOT" \
	    "$dir/tests/cloud-gdrive-host-test.c" \
	    "$dir/userland/desktop/cloudsync/gdrive.c" \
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
	    "$ONLINE/db.c" \
	    "$ONLINE/json.c" \
	    "$ONLINE/words.c" \
	    "$ONLINE/stall.c" \
	    "$ONLINE/detail.c" \
	    "$ONLINE/sync-core.c" \
	    "$ONLINE/sync.c" \
	    "$ONLINE/queue.c" \
	    "$ONLINE/queue-run.c" \
	    "$ONLINE/tls.c" \
	    "$ONLINE/http.c" \
	    "$ONLINE/accounts.c" \
	    "$ONLINE/session.c" \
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
	if timeout 120 "$dir/test" all "$dir/run" "$RUN/certs/ca.pem" \
	    "$MAIN_PORT" "$MAIN_CTRL" "$OTHER_PORT" "$OTHER_CTRL" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: ignore incompleteSearch = true in files.list.
mutate M1 gdrive.c 's/if \(incomplete != 0\) \{/if (0 \&\& incomplete != 0) {/'

# M2: fetch changes/startPageToken AFTER files.list instead of before.
mutate M2 gdrive.c 's/if \(start_tok == NULL\) \{\n\t\tif \(gdrive_fetch_start_token\(gd, line, &start_tok, outcome\) != 0\)\n\t\t\treturn;\n\t\}/if (start_tok == NULL) { start_tok = gdrive_strdup("1"); }/; s/gdrive_clear_incomplete\(gd\);\n\t\terror = gdrive_encode_changes_mark\(start_tok, &page->done\);/gdrive_clear_incomplete(gd); { char *late = NULL; if (gdrive_fetch_start_token(gd, line, &late, outcome) == 0) { error = gdrive_encode_changes_mark(late, &page->done); free(late); } else { error = EIO; } }/'

# M3: assign duplicate-name aliases in arrival order instead of createdTime/id order.
mutate M3 tree.c 's/qsort\(work, count, sizeof\(\*work\), tree_cache_work_cmp\);/{ size_t ai; size_t aj; for (ai = 0U; ai < count; ai++) { for (aj = ai + 1U; aj < count; aj++) { if (strcmp(work[ai].base_name, work[aj].base_name) > 0) { struct tree_cache_work tmp = work[ai]; work[ai] = work[aj]; work[aj] = tmp; } } } }/'

# M4: map all HTTP 403 responses to OL_DENIED.
mutate M4 gdrive.c 's/if \(reply->status == 403\) \{/if (reply->status == 403) { return OL_DENIED;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
