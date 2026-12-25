#!/bin/sh
# Checks on the Linux host that a table with a top or bottom caption inside a
# grid or column flex container does not double-count the caption height when
# the container passes a wrapper height to the table, while author-specified
# pixel heights still exclude the caption and non-caption tables are unchanged.
# Runs with BROWSER_LAYOUT_MEMO_VERIFY=1.
# Last line: browser-table-caption-container-height-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-caption-container-height-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-caption-container-height}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-table-caption-container-height-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

I40 = '<b style="display:inline-block;width:40px;height:9px"></b>'
I60 = '<b style="display:inline-block;width:60px;height:9px"></b>'

def tbl(ts="", cs=""):
    return '<table style="border:3px solid;padding:5px;%s"><caption style="%s">%s</caption><tr><td>%s</table>' % (ts, cs, I40, I60)

CASES = [
    # Grid auto-height stretched table with top & bottom caption
    ("grid auto top", '<div style="display:grid">%s<div>z</div></div>' % tbl(),
     "TABLE0,0,900,62;CAPTION0,0,900,20;TR10,30,880,22"),
    ("grid auto bottom", '<div style="display:grid">%s<div>z</div></div>' % tbl("", "caption-side:bottom"),
     "TABLE0,0,900,62;CAPTION0,42,900,20;TR10,10,880,22"),
    # Grid fixed height 300px stretched table
    ("grid 300px auto top", '<div style="display:grid;height:300px">%s<div>z</div></div>' % tbl(),
     "TABLE0,0,900,171;CAPTION0,0,900,20;TR10,30,880,131"),
    ("grid 300px auto bottom", '<div style="display:grid;height:300px">%s<div>z</div></div>' % tbl("", "caption-side:bottom"),
     "TABLE0,0,900,171;CAPTION0,151,900,20;TR10,10,880,131"),
    # Grid author-specified pixel height (excludes caption)
    ("grid height 90px top", '<div style="display:grid">%s<div>z</div></div>' % tbl("height:90px"),
     "TABLE0,0,900,110;CAPTION0,0,900,20;TR10,30,880,70"),
    ("grid content-box height 90px top", '<div style="display:grid">%s<div>z</div></div>' % tbl("box-sizing:content-box;height:90px"),
     "TABLE0,0,900,126;CAPTION0,0,900,20;TR10,30,880,86"),
    # Grid min-height 120px
    ("grid min-height 120px top", '<div style="display:grid">%s<div>z</div></div>' % tbl("min-height:120px"),
     "TABLE0,0,900,140;CAPTION0,0,900,20;TR10,30,880,100"),
    ("grid min-height 120px bottom", '<div style="display:grid">%s<div>z</div></div>' % tbl("min-height:120px", "caption-side:bottom"),
     "TABLE0,0,900,140;CAPTION0,120,900,20;TR10,10,880,100"),
    # Inline-grid
    ("inline-grid auto top", '<div style="display:inline-grid">%s<div>z</div></div>' % tbl(),
     "TABLE0,0,82,62;CAPTION0,0,82,20;TR10,30,62,22"),
    # Two tables with different caption heights in grid
    ("grid two captions", '<div style="display:grid">%s%s</div>' % (tbl(), tbl("", "height:60px")),
     "TABLE0,0,900,62;CAPTION0,0,900,20;TR10,30,880,22;TABLE0,62,900,102;CAPTION0,62,900,60;TR10,132,880,22"),
    # Non-caption table in grid
    ("grid no caption", '<div style="display:grid"><table style="border:3px solid"><tr><td>%s</table></div>' % I60,
     "TABLE0,0,900,32;TR5,5,890,22"),
    # Flex column auto-height table
    ("flex-col auto top", '<div style="display:flex;flex-direction:column">%s<div>z</div></div>' % tbl(),
     "TABLE0,0,900,62;CAPTION0,0,900,20;TR10,30,880,22"),
    ("flex-col auto bottom", '<div style="display:flex;flex-direction:column">%s<div>z</div></div>' % tbl("", "caption-side:bottom"),
     "TABLE0,0,900,62;CAPTION0,42,900,20;TR10,10,880,22"),
    # Flex column height 200px with auto, 100%, 90px, flex:1
    ("flex-col 200px auto top", '<div style="display:flex;flex-direction:column;height:200px">%s<div>z</div></div>' % tbl(),
     "TABLE0,0,900,62;CAPTION0,0,900,20;TR10,30,880,22"),
    ("flex-col 200px height 100% top", '<div style="display:flex;flex-direction:column;height:200px">%s<div>z</div></div>' % tbl("height:100%"),
     "TABLE0,0,900,180;CAPTION0,0,900,20;TR10,30,880,140"),
    ("flex-col 200px height 90px top", '<div style="display:flex;flex-direction:column;height:200px">%s<div>z</div></div>' % tbl("height:90px"),
     "TABLE0,0,900,110;CAPTION0,0,900,20;TR10,30,880,70"),
    ("flex-col 200px content-box 90px top", '<div style="display:flex;flex-direction:column;height:200px">%s<div>z</div></div>' % tbl("box-sizing:content-box;height:90px"),
     "TABLE0,0,900,126;CAPTION0,0,900,20;TR10,30,880,86"),
    ("flex-col 200px flex:1 top", '<div style="display:flex;flex-direction:column;height:200px">%s<div>z</div></div>' % tbl("flex:1"),
     "TABLE0,0,900,180;CAPTION0,0,900,20;TR10,30,880,140"),
    ("flex-col align-items:start auto top", '<div style="display:flex;flex-direction:column;align-items:start">%s<div>z</div></div>' % tbl(),
     "TABLE0,0,82,62;CAPTION0,0,82,20;TR10,30,62,22"),
    ("flex-col align-items:start flex:1 bottom", '<div style="display:flex;flex-direction:column;align-items:start">%s<div>z</div></div>' % tbl("flex:1", "caption-side:bottom"),
     "TABLE0,0,82,62;CAPTION0,42,82,20;TR10,10,62,22"),
]

html_path = os.path.join(work, "page.html")
with open(html_path, "w") as out:
    out.write(
        '<!DOCTYPE html><style>*{font:16px/20px monospace}body{width:900px;margin:0}</style>'
        '<body><div id=w></div><script>\n'
        'function measure(name, h) {\n'
        '  w.innerHTML = h;\n'
        '  var o = [];\n'
        '  w.querySelectorAll("table,caption,tr").forEach(function(e) {\n'
        '    var r = e.getBoundingClientRect();\n'
        '    o.push(e.tagName + [r.left, r.top, r.width, r.height].map(Math.round));\n'
        '  });\n'
        '  console.log("CHK " + name + " | " + o.join(";"));\n'
        '}\n'
    )
    for name, markup, _ in CASES:
        out.write('measure(%r, %r);\n' % (name, markup))
    out.write('</script></body>\n')

env = os.environ.copy()
env["BROWSER_LAYOUT_MEMO_VERIFY"] = "1"
res = subprocess.run([browser, "--run", "--width=900", "--height=600", html_path],
                     env=env, cwd=work, capture_output=True, text=True, errors="replace", timeout=60)
check(res.returncode == 0, "browser exited 0 with BROWSER_LAYOUT_MEMO_VERIFY=1 (rc=%d)" % res.returncode)
if res.stderr.strip():
    print("stderr:", res.stderr[:500])

got_map = {}
for line in res.stdout.splitlines():
    if line.startswith("CHK "):
        name, val = line[4:].split(" | ", 1)
        got_map[name] = val

for name, _, want in CASES:
    got = got_map.get(name, "<MISSING>")
    check(got == want, "%s (%s)" % (name, "as expected" if got == want else "got %s, expected %s" % (got, want)))

if failures == 0:
    print("browser-table-caption-container-height-host-test: PASS")
else:
    print("browser-table-caption-container-height-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
