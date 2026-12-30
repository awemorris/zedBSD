#!/bin/sh
# Checks URLPattern with the pages of tests/browser-url-pattern, served by a
# server on 127.0.0.1: the lines each page prints are those a desktop browser
# prints (the .want file beside it), for the pages' loading with and without
# --threads.  The pages cover the members and the conversion of the arguments,
# the matching of path and object patterns, the parsing of constructor strings
# and the errors.  Without --threads there are no workers, so the line a
# worker says is looked for with --threads only.
# Last line: browser-url-pattern-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-url-pattern-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-url-pattern}
name=browser-url-pattern-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import functools, http.server, subprocess, sys, threading

browser, pages = sys.argv[1], sys.argv[2]

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=pages))
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
home = 'http://127.0.0.1:%d' % server.server_address[1]

def lines(text):
    return [line[line.find('TT '):] for line in text.splitlines() if 'TT ' in line]

failed = 0
for mode, extra in [('sync', []), ('threads', ['--threads'])]:
    for page in ('api', 'match', 'string', 'bad'):
        run = subprocess.run([browser, '--run', '--settle-ms=2000'] + extra + [home + '/' + page + '.html'],
                             capture_output=True, text=True, errors='replace', timeout=90)
        got = lines(run.stdout)
        with open(pages + '/' + page + '.want', encoding='utf-8') as f:
            want = [line for line in f.read().splitlines() if extra or not line.startswith('TT worker ')]
        wrong = ['line %d: got %r\n      want %r' % (i + 1, got[i] if i < len(got) else None, want[i] if i < len(want) else None)
                 for i in range(max(len(got), len(want))) if (got[i] if i < len(got) else None) != (want[i] if i < len(want) else None)]
        failed += len(wrong)
        if wrong:
            print('FAIL %s %s: %d of %d%s' % (mode, page, len(wrong), len(want), ''.join('\n    ' + w for w in wrong[:int(sys.argv[3])])))
        else:
            print('ok: %s %s (%d lines)' % (mode, page, len(want)))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 "$work/run.py" "$browser" "$root/tests/browser-url-pattern" "${SHOW:-6}"; then
    echo "$name: PASS"
else
    echo "$name: FAIL"
    exit 1
fi
