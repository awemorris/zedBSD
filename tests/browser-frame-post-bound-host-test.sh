#!/bin/sh
# Checks the messages a frame of another origin posts to its parent while the
# parent is busy: as many as the queue between the two holds wait and come in
# order, one more than that is dropped with a line in the console, the frame's
# script goes on, and a message posted later comes.
# Last line: browser-frame-post-bound-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-post-bound-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-post-bound}
name=browser-frame-post-bound-host-test
python=/usr/bin/python3
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/home" || exit 1

# What the browser keeps goes under the work directory.
export HOME="$work/home" XDG_DATA_HOME="$work/home/data" XDG_CONFIG_HOME="$work/home/config" XDG_CACHE_HOME="$work/home/cache"

# The server on a free port, stopped by its pid when the test ends.
port=$("$python" -I -c 'import socket
print(socket.create_server(("127.0.0.1", 0)).getsockname()[1])')
"$python" -I -m http.server "$port" --bind 127.0.0.1 --directory "$root/tests/browser-frame-post-bound" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2> /dev/null' EXIT
trap 'exit 1' INT TERM
tries=0
until "$python" -I -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 1).close()' "$port" 2> /dev/null; do
	tries=$((tries + 1))
	[ "$tries" -lt 50 ] || { echo "$name: FAIL (server)"; exit 1; }
	sleep 0.1
done

# What both documents say, and whether the console told of the dropped ones.
timeout 90 "$browser" --run --threads --settle-ms=16000 "http://127.0.0.1:$port/index.html" > "$work/browser.log" 2>&1
sed -n 's/^.*\(SAID .*\)$/\1/p' "$work/browser.log" | LC_ALL=C sort > "$work/out.got"
grep -q 'A message to another window was dropped' "$work/browser.log" && echo "SAID dropped" >> "$work/out.got"
printf 'SAID came true ordered true after true\nSAID posted 80000\nSAID dropped\n' > "$work/out.want"
if cmp -s "$work/out.want" "$work/out.got"; then
	echo "$name: PASS"
	exit 0
fi
diff "$work/out.want" "$work/out.got"
echo "$name: FAIL"
exit 1
