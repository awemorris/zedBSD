#!/bin/sh
# Checks which frames of a local page load local files: the documents that are
# local files themselves and those made of a string in one do; a sandboxed one,
# the documents of a web server and those made of a string in one do not.
# Each frame names a sheet, an imported sheet,
# a font, a picture, a sound and a script, and a data: sheet that loads in all.
# The pages are copied under the work directory with its path and the port of
# a server of the test's own; what they say is compared with
# tests/browser-frame-local-files/index.want.
# Last line: browser-frame-local-files-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-local-files-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-local-files}
name=browser-frame-local-files-host-test
pages=$root/tests/browser-frame-local-files
python=/usr/bin/python3
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/home" "$work/pages" || exit 1
work=$(cd "$work" && pwd)

# What the browser keeps goes under the work directory.
export HOME="$work/home" XDG_DATA_HOME="$work/home/data" XDG_CONFIG_HOME="$work/home/config" XDG_CACHE_HOME="$work/home/cache"

# The pages, with the directory and the port written in them, and the files they name.
port=$("$python" -I -c 'import socket
print(socket.create_server(("127.0.0.1", 0)).getsockname()[1])')
for page in index.html outer.html inner.html frames.js; do
	sed -e "/^@FRAMES@\$/{r $pages/frames.js" -e "d;}" "$pages/$page" | sed -e "s|@DIR@|$work/pages|g" -e "s|@PORT@|$port|g" > "$work/pages/$page"
done
"$python" -I -c 'import sys, wave
sound = wave.open(sys.argv[1], "wb")
sound.setparams((1, 2, 8000, 0, "NONE", ""))
sound.writeframes(bytes(16000))
sound.close()' "$work/sound.wav" || exit 1
for frame in local local-sandboxed local-string local-string-sandboxed web web-sandboxed web-string web-string-sandboxed; do
	mkdir -p "$work/pages/$frame" || exit 1
	cp "$pages"/files/* "$work/sound.wav" "$work/pages/$frame/" || exit 1
	cp "$root/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf" "$work/pages/$frame/wide.ttf" || exit 1
done

# The server, stopped by its pid when the test ends.
"$python" -I -m http.server "$port" --bind 127.0.0.1 --directory "$work/pages" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2> /dev/null' EXIT
trap 'exit 1' INT TERM
tries=0
until "$python" -I -c 'import socket, sys; socket.create_connection(("127.0.0.1", int(sys.argv[1])), 1).close()' "$port" 2> /dev/null; do
	tries=$((tries + 1))
	[ "$tries" -lt 50 ] || { echo "$name: FAIL (server)"; exit 1; }
	sleep 0.1
done

# The page, with the loader's threads and without.
for how in --threads --no-threads; do
	set -- --run --settle-ms=6000
	[ "$how" = --no-threads ] || set -- "$@" "$how"
	timeout 60 "$browser" "$@" "file://$work/pages/index.html" > "$work/browser.log" 2>&1
	sed -n 's/^.*\(SAID .*\)$/\1/p' "$work/browser.log" > "$work/out.got"
	if ! cmp -s "$pages/index.want" "$work/out.got"; then
		diff "$pages/index.want" "$work/out.got"
		echo "$name: FAIL ($how)"
		exit 1
	fi
done
echo "$name: PASS"
