#!/bin/sh
# Builds and runs, from the top of the tree, the host test of the order of a
# Log Out in sessiond: tests/sessiond-logout-host-test.c with sessiond's real
# session.c, seat.c, sweep-rules.c, fallback-rules.c and the line reading of
# main.c.
#
#   sh tests/sessiond-logout-host-test.sh [BUILD_DIR]
#
# It is never run as root.  Before anything runs, the preprocessed text of the
# included sources is checked to hold no call of the system's kill or fork
# (the sweep's kill(-1, ...) would end every process of the person running
# the test), and the test's own kill is checked on its own without sending.
# LOGOUT_SESSIOND_DIR names another copy of userland/desktop/sessiond.
# Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
top=$(pwd)
out=${1:-build/tmp/sessiond-logout}
sessiond=${LOGOUT_SESSIOND_DIR:-userland/desktop/sessiond}

user=$(id -u)
if [ "$user" = 0 ] || [ -z "$user" ]; then
	echo "FAIL (not to be run as root)"
	exit 1
fi

mkdir -p "$out/include" || exit 1
out=$(cd "$out" && pwd) || exit 1
[ -e "$out/include/uapi" ] || ln -s "$top/include/uapi" "$out/include/uapi" || exit 1
TMPDIR=$out
export TMPDIR

# The line reading of main.c, cut out (main.c does not build on the host).
MAIN=$sessiond/main.c OUT=$out/main-read.inc /usr/bin/python3 -I -c '
import os, re
s = open(os.environ["MAIN"]).read()
parts = []
for head, needed in (("static int\nmain_read_line(", False),
                     ("int\nsessiond_read_line(", True),
                     ("int\nsessiond_read_line_serving(", False)):
    m = re.search(r"^" + re.escape(head) + r"\n.*?^}\n", s, re.S | re.M)
    if m is None:
        if needed:
            raise SystemExit("definition not found: " + head)
        continue
    parts.append(m.group(0))
text = ""
if "main_read_line(" in "".join(parts):
    text += "static int main_read_line(int descriptor, char *line, size_t size, int timeout_ms, int serve_seat);\n"
open(os.environ["OUT"], "w").write(text + "\n".join(parts))
' || { echo "FAIL (extract)"; exit 1; }

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. -I$out/include -I$sessiond -Iuserland/desktop/sessiond"
sources="-DLOGOUT_SEAT_C=\"$sessiond/seat.c\" -DLOGOUT_SESSION_C=\"$sessiond/session.c\" -DLOGOUT_MAIN_C=\"$out/main-read.inc\""
CC=${CC:-cc}

# The included sources call the test's kill and fork, not the system's.
$CC $flags $sources -E tests/sessiond-logout-host-test.c > "$out/preprocessed.i" || { echo "FAIL (preprocess)"; exit 1; }
# The strings (the log's words) are taken out first.
awk '/^int test_replaced_begin;/ { inside = 1; next } /^int test_replaced_end;/ { inside = 0 } inside' "$out/preprocessed.i" |
	sed 's/"\([^"\\]\|\\.\)*"//g' > "$out/replaced.i"
if grep -nwE 'kill|fork|killpg|vfork' "$out/replaced.i"; then
	echo "FAIL (the system's kill or fork is called from the included sources)"
	exit 1
fi
kills=$(grep -cw test_kill "$out/replaced.i")
forks=$(grep -cw test_fork "$out/replaced.i")
if [ "$kills" -lt 5 ] || [ "$forks" -lt 3 ]; then
	echo "FAIL (the replaced text holds test_kill $kills and test_fork $forks times)"
	exit 1
fi

$CC $flags -c "$sessiond/sweep-rules.c" -o "$out/sweep-rules.o" || { echo "FAIL (build sweep-rules)"; exit 1; }
$CC $flags -c "$sessiond/fallback-rules.c" -o "$out/fallback-rules.o" || { echo "FAIL (build fallback-rules)"; exit 1; }
if nm -u "$out/sweep-rules.o" "$out/fallback-rules.o" | grep -wE 'kill|fork|killpg|vfork'; then
	echo "FAIL (the rules call the system's kill or fork)"
	exit 1
fi

$CC $flags $sources tests/sessiond-logout-host-test.c "$out/sweep-rules.o" "$out/fallback-rules.o" -o "$out/test" -lpthread ||
	{ echo "FAIL (build)"; exit 1; }

# The test's kill, before any session runs.
if ! timeout 30 "$out/test" guard; then
	echo "FAIL (guard)"
	exit 1
fi

# Each scenario in a directory of its own, new in every run.
run_dir=$(mktemp -d "$out/run.XXXXXX") || { echo "FAIL (no directory)"; exit 1; }
if ! timeout 180 sh -c '
	bin=$1
	dir=$2
	status=0
	for scenario in quick signed stubborn child twice chatter crash nostart stopped left still late unlisted stop stopdeaf stopchild stopleft; do
		"$bin" "$scenario" "$dir" > "$dir/$scenario.log" 2>&1 || status=1
		cat "$dir/$scenario.log"
	done
	exit $status
' sh "$out/test" "$run_dir"; then
	echo "FAIL"
	exit 1
fi

echo "PASS"
