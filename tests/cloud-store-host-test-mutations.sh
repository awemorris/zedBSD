#!/bin/sh
# Mutation check of tests/cloud-store-host-test.c.
#
#   sh tests/cloud-store-host-test-mutations.sh [WORKDIR]
#
# Each mutation introduces one defect into store.c; the test suite must FAIL
# for every mutation.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/cloud-store-mut}
CC=${CC:-cc}
survived=0
n=0

mkdir -p "$WORK/shim/crypto" "$WORK/shim/ssl"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$WORK/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$WORK/shim/ssl/ssl.h"

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
COMMON_FLAGS="-std=c11 -D_DEFAULT_SOURCE -O2 -Wall -Wextra -I$ROOT/apps/keiland/include -I$WORK/shim"

"$CC" $COMMON_FLAGS -I"$ROOT" -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$WORK/platform-posix.o"
"$CC" $COMMON_FLAGS -I"$ROOT" -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$WORK/connection.o"

mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/userland/desktop/cloudsync" "$dir/tests" "$dir/run"
	cp "$ROOT/userland/desktop/cloudsync/"*.h "$ROOT/userland/desktop/cloudsync/"*.c "$dir/userland/desktop/cloudsync/"
	cp "$ROOT/tests/cloud-store-host-test.c" "$dir/tests/"
	target=$dir/userland/desktop/cloudsync/store.c
	perl -0pi -e "$expr" "$target"
	if cmp -s "$ROOT/userland/desktop/cloudsync/store.c" "$target"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! "$CC" $COMMON_FLAGS -DOL_DB_TEST_HOOKS -DOL_QUEUE_TEST_HOOKS -DCL_STORE_TEST_HOOKS -pthread \
	    -I"$dir" -I"$ROOT" \
	    "$dir/tests/cloud-store-host-test.c" \
	    "$dir/userland/desktop/cloudsync/store.c" \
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
	if timeout 120 "$dir/test" all "$dir/run" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: return 0 when k/w exists without completing deferred move.
mutate M1 's/\t\/\* Completes any pending rename and directory fsyncs before returning 0\. \*\/\n\terror = store_ensure_moved_locked\(store, as->file\);/\tif (w.file != 0ULL && error == 0) { error = 0; } else { error = store_ensure_moved_locked(store, as->file); }/'

# M2: modify clears only k/c/<as->object> instead of any k/c pointing to as->file.
mutate M2 's/if \(error == 0 && fent != NULL && fent->kc_object != NULL\)/if (error == 0 && fent != NULL && fent->kc_object != NULL && strcmp(fent->kc_object, as->object) == 0)/'

# M3: release of displaced file ignores active k/w/<file>.
mutate M3 's/if \(fent->hold_count == 0U && fent->displaced != 0 &&\n\t\t\t    store->recovered != 0 && fent->kw_object == NULL &&\n\t\t\t    fent->kc_object == NULL\)/if (fent->hold_count == 0U && fent->displaced != 0 && store->recovered != 0 && fent->kc_object == NULL)/; s/fent = store_file_find_locked\(store, as->file\);\n\tif \(fent != NULL\)\n\t\tfent->displaced = 0;/fent = store_file_find_locked(store, as->file);/'

# M4: modify renames cache/<n> to edit/<n> before committing k/w.
mutate M4 's/CL_STOP\("modify_before_commit"\);\n\t\t\t\t\terror = ol_db_commit\(store->options\.db, batch\);/(void)store_ensure_moved_locked(store, as->file); CL_STOP("modify_before_commit"); error = ol_db_commit(store->options.db, batch);/'

# M5: finish deletes k/w before calling queue add.
mutate M5 's/CL_STOP\("finish_before_add"\);/{ char kw_m[64]; struct ol_batch *bm = NULL; store_format_kw_key(w->file, kw_m, sizeof(kw_m)); if (ol_batch_new(&bm) == 0) { (void)ol_batch_delete(bm, kw_m); (void)ol_db_commit(store->options.db, bm); ol_batch_free(bm); } } CL_STOP("finish_before_add");/'

# M6: finish skips step 4 (last check) and adds duplicate change.
mutate M6 's/if \(there == 0\) \{/if (1) { (void)there;/'

# M7: finish step 3 compares service version instead of SHA-256.
mutate M7 's/if \(has_replaces == 0 && w\.base_sha256\[0\] != '\''\\0'\'' && strcmp\(sha256, w\.base_sha256\) == 0\)/if (has_replaces == 0 && w.base != NULL && w.base[0] != '\''\\0'\'' && strcmp(version, w.base) == 0)/'

# M8: modify ignores EEXIST when another file writes the same object.
mutate M8 's/if \(existing_file != 0ULL && existing_file != as->file\)/if (0)/'

# M9: second modify overwrites base instead of keeping existing k/w.
mutate M9 's/\/\* Existing write record stays untouched; verify it is not hard-linked\. \*\//if (as->base != NULL) { free(w.base); w.base = strdup(as->base); }/'

# M10: recover ignores boot difference.
mutate M10 's/boot_differs = \(strcmp\(entries\[i\]\.w\.boot, store->options\.boot\) != 0\) \? 1 : 0;/boot_differs = 0;/'

# M11: recover row 8 leaves replaces set on restored write.
mutate M11 's/free\(entries\[i\]\.w\.replaces\);\n\t\t\t\tentries\[i\]\.w\.replaces = strdup\(""\);/if (0) { free(entries[i].w.replaces); }/'

# M12: open ignores options->damaged and keeps stale k/c records.
mutate M12 's/if \(options->damaged != 0U\)/if (0)/'

# M13: recover unlinks unreferenced edit/ files instead of collecting strays.
mutate M13 's/error = store_append_u64_item\(&store->strays, &store->strays_count, &store->strays_cap, fnum\);/{ char ep[PATH_MAX]; if (store_file_path(store, 1, fnum, ep, sizeof(ep)) == 0) (void)store_sys_unlink(ep); }/'

# M14: make_room ignores st_nlink > 1.
mutate M14 's/if \(lstat\(cache_path, &st\) != 0 \|\| !S_ISREG\(st\.st_mode\) \|\| st\.st_nlink > 1\)/if (lstat(cache_path, &st) != 0 || !S_ISREG(st.st_mode))/'

# M15: truncate deletes k/c/<object>.
mutate M15 's/(error = ol_batch_put\(batch, key, json, json_len\);\n\t\t\t\tif \(error == 0\)\n\t\t\t\t\terror = ol_db_commit\(store->options\.db, batch\);\n\t\t\t\tol_batch_free\(batch\);\n\t\t\t\}\n\t\t\tfree\(json\);\n\t\t\}\n\t\}\n\tCL_STOP\("truncate_after_commit"\);)/{ char kcm[OL_DB_KEY_MAX + 1U]; if (store_format_kc_key(as->object, kcm, sizeof(kcm)) == 0) (void)ol_batch_delete(batch, kcm); } $1/'

# M16: finish does not re-read k/w after hash.
mutate M16 's/(error = store_read_write_record\(store->options\.db, file, &w\);\n\t\(void\)pthread_mutex_unlock\(&store->lock\);\n\n\tif \(error != 0\) \{\n\t\tstore->options\.unlock)/if (0) { error = 0; } else { error = store_read_write_record(store->options.db, file, &w); (void)strcpy(w.name, "stale.txt"); }\n\t(void)pthread_mutex_unlock(&store->lock);\n\n\tif (error != 0) {\n\t\tstore->options.unlock/'

# M17: open reuses file numbers from 1 instead of monotonic start epoch.
mutate M17 's/store->start = new_start;/store->start = 0U;/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
