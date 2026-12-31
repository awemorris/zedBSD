#!/bin/sh
# Checks tests/browser-webgl-conformance.py on small suites this test writes itself.  With the headless browser:
# pages that pass, fail, skip, never say they are done, loop for ever and load an image from the other loopback
# origin come out as such, and a page of a later version is left out.  With a stand-in for the browser: the lists'
# version and slow choices, --only, --shard, crashes, --baseline, --resume, the wrong arguments and SIGTERM.  The
# server answers 404 to paths that leave the suite.  Each run works in a new directory under WORK_DIR, and none is
# removed.
# Last line: browser-webgl-conformance-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-conformance-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-conformance}
name=browser-webgl-conformance-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
ulimit -c 0

if /usr/bin/python3 -I - "$root/tests/browser-webgl-conformance.py" "$browser" "$work" <<'PY'
import http.client
import importlib.util
import os
import signal
import struct
import subprocess
import sys
import tempfile
import time
import zlib

tool, browser, work = sys.argv[1], sys.argv[2], tempfile.mkdtemp(prefix="run-", dir=sys.argv[3])
spec = importlib.util.spec_from_file_location("conformance", tool)
conformance = importlib.util.module_from_spec(spec)
spec.loader.exec_module(conformance)
failures = 0


def check(ok, what, detail=""):
	global failures
	if not ok:
		failures += 1
		print("FAIL: %s %s" % (what, detail))


def write(path, text, mode="w"):
	path = os.path.join(work, path)
	os.makedirs(os.path.dirname(path), exist_ok=True)
	with open(path, mode) as stream:
		stream.write(text)
	return path


def read(path):
	with open(os.path.join(work, path)) as stream:
		return stream.read()


def run(suite, out, *options, program=None, mode=""):
	"""Runs the tool; returns its status, its output and the rows of results.tsv by page."""
	command = [sys.executable, "-I", tool, "--suite", os.path.join(work, suite), "--out", os.path.join(work, out),
		   "--browser", program or fake] + list(options)
	done = subprocess.run(command, env=dict(os.environ, FAKE_MODE=mode), capture_output=True, text=True, timeout=300)
	path = os.path.join(work, out, "results.tsv")
	rows = conformance.read_results(path)[1] if os.path.exists(path) else {}
	return done.returncode, done.stdout + done.stderr, rows


def snapshot(suite):
	found = []
	for directory, _, files in os.walk(os.path.join(work, suite)):
		for name in files:
			status = os.stat(os.path.join(directory, name))
			found.append((directory, name, status.st_size, status.st_mtime_ns))
	return sorted(found)


def png(width, height):
	def chunk(kind, data):
		return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
	header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
	pixels = (b"\0" + b"\0\xff\0" * width) * height
	return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b"")


# The stand-in for the browser: it notes the address it was given, then ends the way FAKE_MODE says.
fake = write("fake.sh", """#!/bin/sh
for url in "$@"; do :; done
echo "$url" >> "%s/fake.log"
case $FAKE_MODE in
crash) kill -SEGV $$ ;;
exit) exit 3 ;;
quiet) exit 0 ;;
hang) case $url in *page=a.html) ;; *) sleep 60 & echo "$$ $!" >> "%s/pids"; wait ;; esac ;;
esac
echo 'console: CTS [true,false,"ok"]' >&2
echo 'console: CTS-END' >&2
exec sleep 60
""" % (work, work))
os.chmod(fake, 0o755)

# The pages the browser runs, each reporting to the harness as the suite's pages do.
HEAD = """<!DOCTYPE html><meta charset="utf-8"><body><script>
function report(ok, message, skipped) { window.parent.webglTestHarness.reportResults(location.pathname, ok, message, skipped); }
function done() { window.parent.webglTestHarness.notifyFinished(location.pathname); }
"""
pages = {
	"pass": "report(!!document.createElement('canvas').getContext('webgl') && location.search === '?webglVersion=1&quiet=0', 'context'); done();",
	"fail": "report(true, 'fine'); report(false, 'bad\\tone\\nx'); report(false, 'second'); done();",
	"skip": "report(true, 'a', true); report(true, 'b', true); done();",
	"noend": "report(true, 'only');",
	"loop": "for (;;) {}",
	"cross": "var other = location.hostname === 'localhost' ? '127.0.0.1' : 'localhost'; var image = new Image();"
		 "image.onload = function () { report(image.width === 2, 'loaded'); done(); };"
		 "image.onerror = function () { report(false, 'not loaded from ' + other); done(); };"
		 "image.src = 'http://' + other + ':' + location.port + '/pages/dot.png';",
}
for page, script in pages.items():
	write("real/pages/%s.html" % page, HEAD + script + "</script>\n")
write("real/pages/dot.png", png(2, 2), "wb")
write("real/versions/later.html", HEAD + "done();</script>\n")
write("real/00_test_list.txt", "# a comment\n// another\n\npages/00_test_list.txt\n--min-version 1.0.2 versions/00_test_list.txt\n")
write("real/pages/00_test_list.txt", "".join("%s.html\n" % page for page in pages))
write("real/versions/00_test_list.txt", "--min-version 1.0.10 later.html\n")

before = snapshot("real")
status, output, rows = run("real", "out-real", "--timeout", "5", program=browser)
check(status == 0, "the browser's run ends with 0", output)
wanted = {"pass": ("pass", 1, 0, ""), "fail": ("fail", 1, 2, "bad one x"), "skip": ("skip", 0, 0, ""),
	  "noend": ("timeout", 1, 0, ""), "loop": ("timeout", 0, 0, ""), "cross": ("pass", 1, 0, "")}
check(list(rows) == ["pages/%s.html" % page for page in pages], "the rows are in the lists' order", list(rows))
for page, want in wanted.items():
	row = rows.get("pages/%s.html" % page)
	got = None if row is None else (row.result, row.passed, row.failed, row.message)
	check(got == want, "page " + page, got)
check(sorted(os.listdir(os.path.join(work, "out-real", "log"))) == ["pages_fail.html.log", "pages_loop.html.log", "pages_noend.html.log"],
      "logs of the failed pages only", os.listdir(os.path.join(work, "out-real", "log")))
check("pass rate (skips left out): 40.0% (2 of 5)" in output, "the table's pass rate", output)
check(snapshot("real") == before, "the suite is not written to")

# The server, asked with paths a browser would not send.
os.symlink(fake, os.path.join(work, "real", "outside.html"))
server = conformance.SuiteServer(os.path.join(work, "real"), 1)
for host in ("127.0.0.1", "localhost"):
	for path, want, extra in (("/pages/pass.html", 200, {}), ("/pages/dot.png", 206, {"Range": "bytes=1-3"}),
				  ("/../fake.sh", 404, {}), ("/%2e%2e/fake.sh", 404, {}), ("/pages/..%2F..%2Ffake.sh", 404, {}),
				  ("/pages/../pages/pass.html", 404, {}), ("/outside.html", 404, {}),
				  ("/__frame?page=../fake.sh", 404, {}), ("/__frame?page=pages/pass.html", 200, {})):
		connection = http.client.HTTPConnection(host, server.port, timeout=10)
		connection.request("GET", path, headers=extra)
		answer = connection.getresponse()
		data = answer.read()
		check(answer.status == want, "%s %s is %d" % (host, path, want), answer.status)
		if want == 206:
			check(data == b"PNG", "the range's bytes", data)
		connection.close()
server.close()

# The lists' choices.
write("list/00_test_list.txt", "a.html\n--min-version 1.0.2 b.html\n--min-version 1.0.10 c.html\n--max-version 1.0.2 d.html\n"
      "--slow e.html\n--min-version 1.0.3 sub/00_test_list.txt\n")
write("list/sub/00_test_list.txt", "f.html\n--max-version 1.0.3 g.html\n")
for page in ("a", "b", "c", "d", "e", "sub/f", "sub/g"):
	write("list/%s.html" % page, "")
for options, want in ((("--version", "1.0.2"), "a b d"), (("--version", "1.0.4"), "a b sub/f"),
		      (("--version", "1.0.10"), "a b c sub/f"), (("--slow",), "a b e sub/f"),
		      (("--version", "1.0.3", "--only", "sub/", "--only", "d"), "sub/f sub/g")):
	status, output, rows = run("list", "out-" + "".join(options).replace("/", "_"), "--jobs", "4", *options)
	got = " ".join(page[:-len(".html")] for page in rows)
	check(status == 0 and got == want, "the pages of %s" % (options,), "%r %s" % (got, output))
parts = []
for part in (1, 2, 3):
	rows = run("list", "out-shard-%d" % part, "--version", "1.0.10", "--slow", "--shard", "%d/3" % part)[2]
	parts.append([page[:-len(".html")] for page in rows])
check(parts == [["a", "e"], ["b", "sub/f"], ["c"]], "the shards", parts)

# The process's own ends.
for mode, want in (("crash", ("crash", "signal SIGSEGV")), ("exit", ("crash", "exit 3")), ("quiet", ("empty", ""))):
	status, output, rows = run("list", "out-" + mode, "--only", "a.html", mode=mode)
	got = [(row.result, row.message) for row in rows.values()]
	check(status == 0 and got == [want], "the browser that ends by " + mode, "%r %s" % (got, output))

# The baseline and the resumption.
header = "# version=1.0.4 webgl=1\n"
write("out-base/results.tsv", header + "a.html\tpass\t1\t0\t0.1\t\nb.html\tfail\t0\t1\t0.1\tx\nsub/f.html\tpass\t1\t0\t0.1\t\n")
write("baseline.tsv", header + "a.html\tfail\t0\t1\t0.1\tx\nb.html\tpass\t1\t0\t0.1\t\ngone.html\tpass\t1\t0\t0.1\t\n")
started = read("fake.log")
status, output, rows = run("list", "out-base", "--resume", "--baseline", os.path.join(work, "baseline.tsv"))
check(status == 1 and "broken: 1\n  b.html (fail)\nfixed: 1\n  a.html\nnew: 1\n  sub/f.html\ngone: 1\n  gone.html\n" in output,
      "the four kinds of change", "%d %s" % (status, output))
check(read("fake.log") == started, "a resumption runs no page already done")
status, output, rows = run("list", "out-base", "--resume", "--baseline", os.path.join(work, "out-base", "results.tsv"))
check(status == 0 and "broken: 0\n" in output, "no change ends with 0", output)
write("out-base/results.tsv", header + "a.html\tpass\t1\t0\t0.1\t\nb.html\tpass\t1\t0\t0.1\t\nsub/f.html\tpa")
status, output, rows = run("list", "out-base", "--resume")
check(status == 0 and read("fake.log")[len(started):].count("\n") == 1 and len(rows) == 3, "only the page left is run", output)
status, output, rows = run("list", "out-base", "--resume", "--version", "1.0.10")
check(status == 2 and "cannot resume" in output, "a resumption of another version is refused", output)
for suite, out, options in (("nothing", "out-x", ()), ("list", "list/out", ()), ("list", "out-x", ("--only", "zz")),
			    ("list", "out-x", ("--shard", "4/3")), ("list", "out-x", ("--jobs", "0"))):
	status, output, rows = run(suite, out, *options)
	check(status == 2, "refused: %s %s %s" % (suite, out, options), output)
check(not os.path.exists(os.path.join(work, "list", "out")), "nothing is made in the suite")
status, output, rows = run("list", "out-jobs", "--jobs", "9", "--only", "a.html")
check(status == 0 and "--jobs 9 is taken as 4" in output, "more than 4 jobs", output)

# SIGTERM: the groups started here end, the pages done stay, and --resume runs the rest.
command = [sys.executable, "-I", tool, "--suite", os.path.join(work, "list"), "--out", os.path.join(work, "out-term"),
	   "--browser", fake, "--version", "1.0.10"]
process = subprocess.Popen(command, env=dict(os.environ, FAKE_MODE="hang"), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
pids = []
deadline = time.monotonic() + 30
while time.monotonic() < deadline:
	if os.path.exists(os.path.join(work, "pids")):
		pids = [int(word) for word in read("pids").split()]
	if len(pids) >= 4 and "a.html\tpass" in read("out-term/results.tsv"):
		break
	time.sleep(0.05)
process.send_signal(signal.SIGTERM)
status = process.wait(30)
check(status == 128 + signal.SIGTERM and len(pids) == 4, "SIGTERM ends the run", "%d %s" % (status, pids))


def running(pid):
	try:
		with open("/proc/%d/stat" % pid) as stream:
			return stream.read().rsplit(")", 1)[1].split()[0] != "Z"
	except OSError:
		return False


time.sleep(0.5)
check(not [pid for pid in pids if running(pid)], "no child is left", [pid for pid in pids if running(pid)])
rows = conformance.read_results(os.path.join(work, "out-term", "results.tsv"))[1]
check(list(rows) == ["a.html"], "the page done is kept", list(rows))
status, output, rows = run("list", "out-term", "--version", "1.0.10", "--resume")
check(status == 0 and len(rows) == 4, "--resume runs the rest", output)

print("work directory: " + work)
sys.exit(1 if failures else 0)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
