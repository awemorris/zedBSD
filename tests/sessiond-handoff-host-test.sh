#!/bin/sh
# Builds and runs, from the top of the tree,
# tests/sessiond-handoff-host-test.c: sessiond's real greeter.c, session.c,
# seat.c and the line reading of main.c, with fake greeters and sessions.
#
#   sh tests/sessiond-handoff-host-test.sh [BUILD_DIR]
#
# SESSIOND_DIR names another copy of userland/desktop/sessiond (its .c and .h
# files).  It is never run as root.  Before anything runs, the build is
# refused when the sources still call the real kill or waitpid: session.c
# ends a user's processes with kill(-1, ...), which on the host would end
# every process of the person running it.  Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
top=$(pwd)
out=${1:-build/tmp/sessiond-handoff}
dir=${SESSIOND_DIR:-userland/desktop/sessiond}

user=$(id -u)
if [ "$user" = 0 ] || [ -z "$user" ]; then
	echo "FAIL (not to be run as root)"
	exit 1
fi

mkdir -p "$out/include" || exit 1
out=$(cd "$out" && pwd) || exit 1
dir=$(cd "$dir" && pwd) || exit 1
if [ ! -e "$out/include/uapi" ]; then
	ln -s "$top/include/uapi" "$out/include/uapi" || exit 1
fi

# The line reading of main.c, cut out (main.c does not build on the host).
MAIN=$dir/main.c OUT=$out/main-read.inc /usr/bin/python3 -I -c '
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

# Whether the sources under test have the greeter left to end by itself.
has_left=0
if grep -q "sessiond_greeter_left_tick" "$dir/greeter.c"; then
	has_left=1
fi

flags="-std=gnu11 -D_GNU_SOURCE -U_FORTIFY_SOURCE -g -I. -I$out/include -I$dir"
defines="-DTEST_HAS_LEFT=$has_left
	-DSESSIOND_GREETER_SOURCE=\"$dir/greeter.c\"
	-DSESSIOND_SESSION_SOURCE=\"$dir/session.c\"
	-DSESSIOND_MAIN_SOURCE=\"$out/main-read.inc\""

# The sources after the preprocessor must not call the real kill or waitpid.
${CC:-cc} $flags $defines -E tests/sessiond-handoff-host-test.c -o "$out/test.i" ||
	{ echo "FAIL (preprocess)"; exit 1; }
if ! awk '
	/^# [0-9]+ "/ { file = $3; next }
	file ~ /(greeter\.c|session\.c|main-read\.inc)"$/ && /(^|[^A-Za-z0-9_])(kill|killpg|waitpid)[ \t]*\(/ {
		print file ": " $0; bad = 1
	}
	END { exit bad }
' "$out/test.i"; then
	echo "FAIL (a real kill or waitpid is left in the sources under test)"
	exit 1
fi

${CC:-cc} $flags $defines -c tests/sessiond-handoff-host-test.c -o "$out/test.o" ||
	{ echo "FAIL (build)"; exit 1; }
${CC:-cc} $flags -c "$dir/seat.c" -o "$out/seat.o" ||
	{ echo "FAIL (build seat.c)"; exit 1; }

# Nor may any object refer to them by their own names (--wrap then catches one).
for object in "$out/test.o" "$out/seat.o"; do
	if nm -u "$object" | grep -wE 'kill|killpg|waitpid' >/dev/null; then
		echo "FAIL (a real kill or waitpid in $object)"
		exit 1
	fi
done

${CC:-cc} "$out/test.o" "$out/seat.o" -no-pie -Wl,--wrap=kill -Wl,--wrap=waitpid \
    -Wl,--unresolved-symbols=ignore-all -o "$out/test" ||
	{ echo "FAIL (link)"; exit 1; }

if ! timeout 60 "$out/test" 2>"$out/log"; then
	grep -a "^FAIL " "$out/log" | head -40
	echo "see $out/log"
	echo FAIL
	exit 1
fi
echo PASS
