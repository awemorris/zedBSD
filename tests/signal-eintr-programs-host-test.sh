#!/bin/sh
# Verifies that host-buildable programs which rely on EINTR from signal
# handlers exit identically whether signal(3) sets SA_RESTART or not.
#
#   sh tests/signal-eintr-programs-host-test.sh
#
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
PYTHON=${PYTHON:-/usr/bin/python3}
NAME=signal-eintr-programs-host-test

mkdir -p "$ROOT/build/tmp" || exit 2
WORK=$(mktemp -d "$ROOT/build/tmp/signal-eintr-programs.XXXXXX") || exit 2
export TMPDIR="$WORK"

cat >"$WORK/wrap_restart.c" <<'EOF'
#include <signal.h>
#include <string.h>

typedef void (*sig_fn)(int);

sig_fn
__wrap_signal(int sig, sig_fn handler)
{
	struct sigaction action;
	struct sigaction previous;

	memset(&action, 0, sizeof(action));
	action.sa_handler = handler;
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESTART;
	if (sigaction(sig, &action, &previous) != 0)
		return SIG_ERR;
	return previous.sa_handler;
}
EOF

cat >"$WORK/wrap_norestart.c" <<'EOF'
#include <signal.h>
#include <string.h>

typedef void (*sig_fn)(int);

sig_fn
__wrap_signal(int sig, sig_fn handler)
{
	struct sigaction action;
	struct sigaction previous;

	memset(&action, 0, sizeof(action));
	action.sa_handler = handler;
	sigemptyset(&action.sa_mask);
	action.sa_flags = 0;
	if (sigaction(sig, &action, &previous) != 0)
		return SIG_ERR;
	return previous.sa_handler;
}
EOF

CFLAGS="-O1 -g -Wall -Wextra -Werror -I$ROOT"

"$CC" $CFLAGS -c "$WORK/wrap_restart.c" -o "$WORK/wrap_restart.o" || exit 2
"$CC" $CFLAGS -c "$WORK/wrap_norestart.c" -o "$WORK/wrap_norestart.o" || exit 2

"$CC" $CFLAGS -Wl,--wrap=signal \
	"$ROOT/userland/base/dd/main.c" \
	"$ROOT/userland/base/dd/tables.c" \
	"$WORK/wrap_restart.o" \
	-o "$WORK/dd_restart" || exit 2

"$CC" $CFLAGS -Wl,--wrap=signal \
	"$ROOT/userland/base/dd/main.c" \
	"$ROOT/userland/base/dd/tables.c" \
	"$WORK/wrap_norestart.o" \
	-o "$WORK/dd_norestart" || exit 2

"$CC" $CFLAGS -Wl,--wrap=signal \
	"$ROOT/userland/base/cron/main.c" \
	"$ROOT/userland/base/common/allow.c" \
	"$WORK/wrap_restart.o" \
	-o "$WORK/cron_restart" || exit 2

"$CC" $CFLAGS -Wl,--wrap=signal \
	"$ROOT/userland/base/cron/main.c" \
	"$ROOT/userland/base/common/allow.c" \
	"$WORK/wrap_norestart.o" \
	-o "$WORK/cron_norestart" || exit 2

"$PYTHON" - "$WORK/dd_norestart" "$WORK/dd_restart" "$WORK/cron_norestart" "$WORK/cron_restart" <<'PY'
import os
import signal
import subprocess
import sys
import time

dd_norestart, dd_restart, cron_norestart, cron_restart = sys.argv[1:5]
failed = 0


def run_dd(binary, label):
    read_fd, write_fd = os.pipe()
    proc = subprocess.Popen(
        [binary],
        stdin=read_fd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    os.close(read_fd)
    try:
        time.sleep(0.15)
        proc.send_signal(signal.SIGINT)
        try:
            out, err = proc.communicate(timeout=2.0)
            rc = proc.returncode
        except subprocess.TimeoutExpired:
            proc.kill()
            out, err = proc.communicate()
            print(f"FAIL {label}: timed out waiting for dd to exit on SIGINT")
            return None
    finally:
        os.close(write_fd)

    err_text = err.decode("utf-8", "replace")
    if rc != -signal.SIGINT:
        print(f"FAIL {label}: expected rc={-signal.SIGINT}, got {rc}, stderr={err_text!r}")
        return None
    if "0+0 records in\n0+0 records out\n" not in err_text:
        print(f"FAIL {label}: unexpected stderr={err_text!r}")
        return None
    print(f"PASS {label}: rc={rc}, stderr={err_text.strip()!r}")
    return (rc, err_text)


def run_cron(binary, label):
    proc = subprocess.Popen(
        [binary],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    time.sleep(0.15)
    proc.send_signal(signal.SIGTERM)
    try:
        out, err = proc.communicate(timeout=2.0)
        rc = proc.returncode
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.communicate()
        print(f"FAIL {label}: timed out waiting for cron to exit on SIGTERM")
        return None
    if rc != 0:
        print(f"FAIL {label}: expected rc=0, got {rc}")
        return None
    print(f"PASS {label}: rc={rc}")
    return rc


res_dd_off = run_dd(dd_norestart, "dd (signal without SA_RESTART)")
res_dd_on = run_dd(dd_restart, "dd (signal with SA_RESTART)")
if res_dd_off is None or res_dd_on is None:
    failed = 1
elif res_dd_off != res_dd_on:
    print(f"FAIL dd: mismatch between variants: {res_dd_off!r} != {res_dd_on!r}")
    failed = 1

res_cron_off = run_cron(cron_norestart, "cron (signal without SA_RESTART)")
res_cron_on = run_cron(cron_restart, "cron (signal with SA_RESTART)")
if res_cron_off is None or res_cron_on is None:
    failed = 1
elif res_cron_off != res_cron_on:
    print(f"FAIL cron: mismatch between variants: {res_cron_off!r} != {res_cron_on!r}")
    failed = 1

sys.exit(failed)
PY
status=$?

if [ "$status" -eq 0 ]; then
	echo "$NAME: PASS"
	exit 0
fi
echo "$NAME: FAIL"
exit 1
