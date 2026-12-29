#!/bin/sh
# Builds and runs tests/kern-irq-table-host-test.c (plain, ASan/UBSan, and TSan).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/kern-irq-table.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
status=0

cat >"$WORK/host_pthread.c" <<'EOF'
#include <pthread.h>

static pthread_mutex_t table_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t worker_thread;

void
host_mutex_lock(void)
{
	pthread_mutex_lock(&table_mutex);
}

void
host_mutex_unlock(void)
{
	pthread_mutex_unlock(&table_mutex);
}

int
host_thread_start(void *(*fn)(void *), void *arg)
{
	return pthread_create(&worker_thread, NULL, fn, arg);
}

void
host_thread_join(void)
{
	(void)pthread_join(worker_thread, NULL);
}
EOF

CC=${CC:-clang}
inc=$("$CC" -print-file-name=include 2>/dev/null)
if [ "$CC" = clang ]; then
	inc=$(clang -print-resource-dir)/include
fi

for mode in plain asan tsan; do
	flags=""
	if [ "$mode" = asan ]; then
		flags="-fsanitize=address,undefined -fno-sanitize-recover=all"
	elif [ "$mode" = tsan ]; then
		flags="-fsanitize=thread -fno-sanitize-recover=all"
	fi
	# shellcheck disable=SC2086
	if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$inc" -DKERN_UAPI_NATIVE $flags -c \
	    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" \
	    "$TREE/tests/kern-irq-table-host-test.c" -o "$WORK/test-$mode.o" \
	    >"$WORK/build-$mode.log" 2>&1 ||
	   ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror $flags -c \
	    "$WORK/host_pthread.c" -o "$WORK/pthread-$mode.o" \
	    >>"$WORK/build-$mode.log" 2>&1 ||
	   ! "$CC" $flags "$WORK/test-$mode.o" "$WORK/pthread-$mode.o" \
	    -lpthread -o "$WORK/test-$mode" \
	    >>"$WORK/build-$mode.log" 2>&1; then
		echo "$mode: BUILD FAILED (see $WORK/build-$mode.log)"
		status=1
		continue
	fi
	if timeout 120 "$WORK/test-$mode" >"$WORK/run-$mode.log" 2>&1; then
		echo "$mode: PASS"
	else
		echo "$mode: FAIL (see $WORK/run-$mode.log)"
		status=1
	fi
done

exit $status
