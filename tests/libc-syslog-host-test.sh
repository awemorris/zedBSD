#!/bin/sh
# Builds tests/libc-syslog-host-test.c over src/libc/syslog.c and
# userland/base/syslogd/main.c and checks vsyslog() / syslogd truncation and
# UTF-8 boundary handling under AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/libc-syslog-host-test.sh [WORKDIR]
#
# The last line is `libc-syslog-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-syslog}
SRC=${SRC_LIBC:-$ROOT/src/libc}
SYSLOGD_MAIN=${SYSLOGD_MAIN:-$ROOT/userland/base/syslogd/main.c}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd)

pkt_size=$(awk '/^#define[[:space:]]+PACKET_BUF_STORAGE_SIZE[[:space:]]+/ { gsub(/U$/, "", $3); print $3; exit }' "$ROOT/include/kern/net/packet-buf.h")
if [ -z "$pkt_size" ]; then
	echo "cannot find PACKET_BUF_STORAGE_SIZE in include/kern/net/packet-buf.h"
	exit 2
fi

syslogd_buf=$(awk '/char message\[[0-9]+\];/ { match($0, /[0-9]+/); print substr($0, RSTART, RLENGTH); exit }' "$SYSLOGD_MAIN")
if [ -z "$syslogd_buf" ]; then
	echo "cannot find message buffer size in $SYSLOGD_MAIN"
	exit 2
fi

awk '
	/^static size_t$/ { want = 1 }
	want {
		print
		if ($0 == "}") exit
	}' "$SYSLOGD_MAIN" >"$WORK/syslogd-trunc.inc"
if [ ! -s "$WORK/syslogd-trunc.inc" ]; then
	echo "cannot extract truncate_message from $SYSLOGD_MAIN"
	exit 2
fi

SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"

for file in "$SRC/syslog.c" "$SRC/syslog-expand.c"; do
	"$CC" -std=gnu11 -O1 -g $SAN -Wall -Wextra -Werror -D_GNU_SOURCE -include stdarg.h \
		-Dsyslog=zed_syslog -Dvsyslog=zed_vsyslog -Dopenlog=zed_openlog \
		-Dcloselog=zed_closelog -Dsetlogmask=zed_setlogmask \
		-Dconnect=test_connect \
		-I"$SRC" -c "$file" -o "$WORK/$(basename "$file" .c).o" || exit 2
done

"$CC" -std=gnu11 -O1 -g $SAN -Wall -Wextra -Werror -Wno-unused-function -D_GNU_SOURCE \
	-DPACKET_BUF_STORAGE_SIZE_HEADER="$pkt_size" \
	-DSYSLOGD_MSG_BUF_SIZE="$syslogd_buf" \
	-I"$WORK" "$ROOT/tests/libc-syslog-host-test.c" \
	"$WORK/syslog.o" "$WORK/syslog-expand.o" -o "$WORK/test" || exit 2

cd "$WORK" || exit 2
if timeout 30 ./test; then
	exit 0
fi
exit 1
