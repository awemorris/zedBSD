#!/bin/sh
# Checks on the Linux host which scripts of a document run under the response
# header and the frame attribute that say whether it may run scripts: none of
# its classic and module scripts where scripts are not allowed (and no module
# they name is asked for), all of them where scripts are allowed.
# Last line: browser-document-script-policy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-document-script-policy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-document-script-policy}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-document-script-policy-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import subprocess, sys, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0
asked = []

SCRIPTS = """<script>console.log('ran classic')</script>
<script src="/classic.js"></script>
<script src="/defer.js" defer></script>
<script type="module">import '/dependency.js'; console.log('ran module')</script>
<script type="module">console.log('ran second module'); import('/dynamic.js')</script>
<script type="module" src="/module.js"></script>
<div><template shadowrootmode="open"><script type="module">console.log('ran shadow module')</script></template></div>
<script nomodule>console.log('ran nomodule')</script>"""
PAGE = "<!DOCTYPE html><meta charset=utf-8><title>t</title><body>" + SCRIPTS
RUN = ["classic", "classic.js", "defer.js", "dependency.js", "dynamic.js", "module", "module.js", "second module", "shadow module"]
FRAME = '<!DOCTYPE html><meta charset=utf-8><title>t</title><body><iframe %s srcdoc="%s"></iframe>'
INNER = "<script>console.log('ran classic')</script><script type=module>console.log('ran module')</script>"

# A document that imports a module in its frame's realm, and tells whether the import settled and that the page loaded.
IMPORT = """<!DOCTYPE html><meta charset=utf-8><title>t</title><body><iframe id=f %s srcdoc="<p>x</p>"></iframe><script>
f.onload = function () {
  function settled() { console.log('ran settled'); }
  f.contentWindow.console.log = function (text) { console.log(text); };
  f.contentWindow.eval("import('" + location.origin + "/dynamic.js')").then(settled, settled);
};
addEventListener('load', function () { console.log('ran load'); });
</script>"""

# The path of each document, its policy header, its markup, and the scripts that run in it.
CASES = {
    "/plain": (None, PAGE, RUN),
    "/scripts": ("sandbox allow-scripts", PAGE, RUN),
    "/none": ("sandbox", PAGE, []),
    "/forms": ("sandbox allow-forms allow-same-origin", PAGE, []),
    "/frame-plain": (None, FRAME % ("", INNER), ["classic", "module"]),
    "/frame-scripts": (None, FRAME % ("sandbox=allow-scripts", INNER), ["classic", "module"]),
    "/frame-none": (None, FRAME % ("sandbox", INNER), []),
    "/import-plain": (None, IMPORT % "", ["dynamic.js", "load", "settled"]),
    "/import-scripts": (None, IMPORT % "sandbox='allow-same-origin allow-scripts'", ["dynamic.js", "load", "settled"]),
    "/import-none": (None, IMPORT % "sandbox=allow-same-origin", ["load"]),
    "/frame-inherits": ("sandbox", FRAME % ("", INNER), []),
}


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


class Handler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def do_GET(self):
        asked.append(self.path)
        policy = None
        kind = "text/javascript"
        if self.path in CASES:
            policy, body, _ = CASES[self.path]
            kind = "text/html; charset=utf-8"
        else:
            body = "console.log('ran %s')" % self.path[1:]
        payload = body.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Access-Control-Allow-Origin", "*")
        if policy is not None:
            self.send_header("Content-Security-Policy", policy)
        self.end_headers()
        self.wfile.write(payload)


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()

try:
    for path, (policy, body, expected) in CASES.items():
        del asked[:]
        url = "http://127.0.0.1:%d%s" % (server.server_port, path)
        result = subprocess.run([browser, "--run", "--settle-ms=500", url], cwd=work,
                                capture_output=True, text=True, errors="replace", timeout=60)
        ran = sorted(line[4:] for line in result.stdout.splitlines() if line.startswith("ran "))
        check(result.returncode == 0, "%s: the browser ends well (%d)" % (path, result.returncode))
        check(path in asked, "%s: the document was read" % path)
        check(ran == expected, "%s: ran %s, expected %s" % (path, ran, expected))

        # Only a module that runs asks for what it imports.
        if expected in ([], ["load"]):
            check("/dependency.js" not in asked and "/dynamic.js" not in asked, "%s: no import is asked for (%s)" % (path, asked))
finally:
    server.shutdown()
    server.server_close()

print("browser-document-script-policy-host-test: %s" % ("PASS" if failures == 0 else "FAIL"))
sys.exit(0 if failures == 0 else 1)
PY
