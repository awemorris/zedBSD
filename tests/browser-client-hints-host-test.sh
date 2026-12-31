#!/bin/sh
# Checks the names the browser gives itself, against an https server of its
# own on 127.0.0.1 that asks for the client hints: the Sec-CH-UA lines and
# navigator.userAgentData state the brands and versions of a Chromium browser
# without a brand of its own (tests/browser-client-hints/index.want), both
# state the same, and the User-Agent ends with the browser's own name.
# Last line: browser-client-hints-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-client-hints-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-client-hints}
name=browser-client-hints-host-test
pages=$root/tests/browser-client-hints
python=/usr/bin/python3
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/home" || exit 1

# What the browser keeps goes under the work directory.
export HOME="$work/home" XDG_DATA_HOME="$work/home/data" XDG_CONFIG_HOME="$work/home/config" XDG_CACHE_HOME="$work/home/cache"

# A certificate of localhost, made for this run.
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=localhost \
	-addext "subjectAltName=DNS:localhost,IP:127.0.0.1" \
	-keyout "$work/key.pem" -out "$work/cert.pem" 2> "$work/openssl.log" || { echo "$name: FAIL (certificate)"; exit 1; }
cat "$work/cert.pem" "$work/key.pem" > "$work/both.pem"

# The server on a free port, stopped by its pid when the test ends.
port=$("$python" -I -c 'import socket
print(socket.create_server(("127.0.0.1", 0)).getsockname()[1])')
"$python" -I "$pages/serve.py" "$pages" "$port" "$work/both.pem" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2> /dev/null' EXIT
trap 'exit 1' INT TERM
tries=0
until "$python" -I -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 1).close()' "$port" 2> /dev/null; do
	tries=$((tries + 1))
	[ "$tries" -lt 50 ] || { echo "$name: FAIL (server)"; exit 1; }
	sleep 0.1
done

# The lines the page says.
timeout 120 "$browser" --run --threads --settle-ms=8000 --ca-file="$work/both.pem" "https://localhost:$port/index.html" > "$work/out.log" 2>&1
sed -n 's/^.*\(CH .*\)$/\1/p' "$work/out.log" > "$work/out.got"
if cmp -s "$pages/index.want" "$work/out.got"; then
	echo "$name: PASS"
	exit 0
fi
diff "$pages/index.want" "$work/out.got"
echo "$name: FAIL"
exit 1
