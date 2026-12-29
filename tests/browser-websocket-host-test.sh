#!/bin/sh
# Checks WebSocket against a server of its own on 127.0.0.1: the lines each
# page of tests/browser-websocket writes to the console (the constructor, the
# handshakes that fail, text and binary messages and closing, frames that
# break the protocol, a close nobody answers, workers, frames, policies and
# mixed content) are those a desktop browser reports, over ws and, with a
# certificate made here, over wss.
# Last line: browser-websocket-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-websocket-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-websocket}
name=browser-websocket-host-test
pages=$root/tests/browser-websocket
python=/usr/bin/python3
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A certificate of localhost, made for this run.
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=localhost \
	-addext "subjectAltName=DNS:localhost,IP:127.0.0.1" \
	-keyout "$work/key.pem" -out "$work/cert.pem" 2> "$work/openssl.log" || { echo "$name: FAIL (certificate)"; exit 1; }
cat "$work/cert.pem" "$work/key.pem" > "$work/both.pem"

# Two free ports, one for ws and one for wss.
ports=$("$python" -I -c 'import socket
a = socket.create_server(("127.0.0.1", 0)); b = socket.create_server(("127.0.0.1", 0))
print(a.getsockname()[1], b.getsockname()[1])')
port=${ports% *}
tls_port=${ports#* }

# The server, stopped by its pid when the test ends.
"$python" -I "$pages/serve.py" "$pages" "$port" "$tls_port" "$work/both.pem" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2> /dev/null' EXIT
trap 'exit 1' INT TERM
tries=0
until "$python" -I -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 1).close()' "$port" 2> /dev/null; do
	tries=$((tries + 1))
	[ "$tries" -lt 50 ] || { echo "$name: FAIL (server)"; exit 1; }
	sleep 0.1
done

# One page: its name, the settle time, and "tls" for https or "worker" for a
# run with dedicated workers.
failed=0
page() {
	label=$1
	url=http://127.0.0.1:$port/$1.html
	option=
	if [ "${3:-}" = tls ]; then
		label="$1 tls"
		url=https://localhost:$tls_port/$1.html
		option=--ca-file=$work/both.pem
	fi
	out=$work/$(echo "$label" | tr ' ' '-').log
	if [ "${3:-}" = worker ]; then
		BROWSER_WORKER=1 timeout 120 "$browser" --run --async --threads --follow=1 --settle-ms="$2" "$url" > "$out" 2>&1
	else
		timeout 120 "$browser" --run --threads --settle-ms="$2" $option "$url" > "$out" 2>&1
	fi
	sed -n 's/^.*\(TT .*\)$/\1/p' "$out" > "$out.got"
	if cmp -s "$pages/$1.want" "$out.got"; then
		echo "ok: $label"
	else
		echo "FAIL: $label"
		diff "$pages/$1.want" "$out.got" | head -40
		failed=1
	fi
}

page ctor 8000
page fail 8000
page fail 8000 tls
page open 8000
page open 8000 tls
page broken 8000
page slow 15000
page stuck 20000
page binary 15000
page place 8000 worker
page mixed 3000 tls

# Each blocked connection of the https page is said on its console.
lines=$(grep -c 'Mixed Content: The page at' "$work/mixed-tls.log")
if [ "$lines" = 4 ]; then
	echo "ok: mixed console"
else
	echo "FAIL: mixed console ($lines lines)"
	failed=1
fi

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
