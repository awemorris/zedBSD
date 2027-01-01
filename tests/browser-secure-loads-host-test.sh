#!/bin/sh
# Checks what a page loads from an http address of another machine, against a
# server of its own on this machine that answers TLS and plain requests on one
# port: a page that came over https, and a document it embeds, gets its images
# and sounds over https and no script, module, sheet, font or script's request
# over http, whether it names them so or a redirect does; an http address of
# this machine itself stays usable.  A page that came over http loads all.
# 0.0.0.0 stands for the address of another machine.
# What the pages say and which scheme each request came over are compared
# with tests/browser-secure-loads/index.want.
# Last line: browser-secure-loads-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-secure-loads-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-secure-loads}
name=browser-secure-loads-host-test
pages=$root/tests/browser-secure-loads
python=/usr/bin/python3
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/home" || exit 1

# What the browser keeps goes under the work directory.
export HOME="$work/home" XDG_DATA_HOME="$work/home/data" XDG_CONFIG_HOME="$work/home/config" XDG_CACHE_HOME="$work/home/cache"

# A certificate of the two addresses, made for this run.
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=localhost \
	-addext "subjectAltName=DNS:localhost,IP:127.0.0.1,IP:0.0.0.0" \
	-keyout "$work/key.pem" -out "$work/cert.pem" 2> "$work/openssl.log" || { echo "$name: FAIL (certificate)"; exit 1; }
cat "$work/cert.pem" "$work/key.pem" > "$work/both.pem"

# The server on a free port, stopped by its pid when the test ends.
port=$("$python" -I -c 'import socket
print(socket.create_server(("127.0.0.1", 0)).getsockname()[1])')
"$python" -I "$pages/serve.py" "$pages" "$port" "$work/both.pem" "$work/requests.log" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2> /dev/null' EXIT
trap 'exit 1' INT TERM
tries=0
until "$python" -I -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 1).close()' "$port" 2> /dev/null; do
	tries=$((tries + 1))
	[ "$tries" -lt 50 ] || { echo "$name: FAIL (server)"; exit 1; }
	sleep 0.1
done

# The page over each scheme: what it says and the requests that came for it.
: > "$work/out.got"
for scheme in http https; do
	timeout 60 "$browser" --run --threads --settle-ms=4000 --ca-file="$work/both.pem" "$scheme://localhost:$port/$scheme-page/index.html" > "$work/$scheme.log" 2>&1
	sed -n 's/^.*\(SAID .*\)$/\1/p' "$work/$scheme.log" >> "$work/out.got"
	grep "^$scheme-page " "$work/requests.log" | LC_ALL=C sort -u >> "$work/out.got"
done
if cmp -s "$pages/index.want" "$work/out.got"; then
	echo "$name: PASS"
	exit 0
fi
diff "$pages/index.want" "$work/out.got"
echo "$name: FAIL"
exit 1
