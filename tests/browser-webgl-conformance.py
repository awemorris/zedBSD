#!/usr/bin/env python3
"""Runs the pages of the Khronos WebGL conformance suite in the headless browser, on the host.

 python3 tests/browser-webgl-conformance.py --suite DIR --out DIR
     [--browser PATH] [--version 1.0.4] [--webgl 1|2] [--only PREFIX]... [--jobs N] [--timeout S]
     [--slow] [--shard K/N] [--baseline FILE.tsv] [--resume]

DIR of --suite holds the suite's 00_test_list.txt (the suite is not part of this tree); nothing is written
in it.  The pages come from the lists, filtered by version as the suite's own harness does, and each one
runs in a browser process of its own, served over http on the loopback interface inside a frame that
gives it the harness object the pages report to.  --out receives results.tsv (page, result, passed,
failed, seconds, first failure) and log/ with the standard error of the pages that failed.  --baseline
compares with an earlier results.tsv and names the pages that broke, were fixed, are new or are gone.

A result is pass, fail, skip, timeout, crash or empty (the process ended without the page saying it was
done).  The exit status is 0 when the run finished, 1 when --baseline shows a broken page, 2 for wrong
arguments or environment, and 128 plus the signal's number when the run was interrupted.

zedBSD
Copyright (C) 2026 Awe Morris
SPDX-License-Identifier: Zlib
"""
import argparse
import collections
import http.server
import json
import os
import select
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.parse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The results a page can have, in the order of the summary's columns.
RESULTS = ("pass", "fail", "skip", "timeout", "crash", "empty")

# The results whose page's standard error is kept.
LOGGED = ("fail", "timeout", "crash", "empty")

# The most of a page's standard error that is kept, and of one line that is read, in bytes.
LOG_LIMIT = 1 << 20

# The most jobs at once.
MOST_JOBS = 4

# The longest virtual time the browser accepts, in milliseconds.
MOST_SETTLE = 60000

# How long the reports are still read once the page said it is done, and a stopped process is waited for, in seconds.
AFTER_END = 0.5
AFTER_TERM = 3.0

# The Vulkan driver used when the environment names none: Mesa's software one.
SOFTWARE_VULKAN = "/usr/share/vulkan/icd.d/lvp_icd.json"

# The types of the files the suite holds, by the end of their names.
TYPES = {
	".html": "text/html; charset=utf-8",
	".xhtml": "application/xhtml+xml",
	".js": "text/javascript; charset=utf-8",
	".css": "text/css",
	".json": "application/json",
	".txt": "text/plain; charset=utf-8",
	".vert": "text/plain; charset=utf-8",
	".frag": "text/plain; charset=utf-8",
	".png": "image/png",
	".jpg": "image/jpeg",
	".gif": "image/gif",
	".webp": "image/webp",
	".bmp": "image/bmp",
	".svg": "image/svg+xml",
	".mp4": "video/mp4",
	".webm": "video/webm",
	".ogv": "video/ogg",
}

# The frame's page: it gives the harness object the suite's pages report to, then opens the page.  A build that
# cannot make a context of the version asked skips the page, as the suite's own page does.  A timer that does
# nothing keeps the headless browser from judging the page settled, and ending, before it has reported.
FRAME = """<!DOCTYPE html>
<meta charset="utf-8">
<body><script>
function say(success, skipped, msg) {
  console.log("CTS " + JSON.stringify([success, skipped, String(msg === undefined ? "" : msg).slice(0, 300)]));
}
window.webglTestHarness = {
  reportResults: function (url, success, msg, skipped) { say(!!success, !!skipped, msg); },
  notifyFinished: function (url) { console.log("CTS-END"); }
};
setInterval(function () {}, 100);
var context = null;
var canvas = document.createElement("canvas");
var names = %(names)s;
for (var i = 0; i < names.length && !context; i++) {
  try { context = canvas.getContext(names[i]); } catch (error) {}
}
if (!context) {
  say(true, true, "no WebGL context");
  console.log("CTS-END");
} else {
  var frame = document.createElement("iframe");
  frame.width = 800;
  frame.height = 600;
  frame.src = %(source)s;
  document.body.appendChild(frame);
}
</script>
"""

# What one page came to: the fields of a line of results.tsv.
Row = collections.namedtuple("Row", "page result passed failed seconds message")


class UsageError(Exception):
	"""An argument or a part of the environment that keeps the run from starting."""


def version_key(text):
	"""Returns a version as a tuple of numbers, so that 1.0.10 comes after 1.0.4."""
	try:
		numbers = [int(part) for part in text.split(".")]
	except ValueError:
		raise UsageError("not a version: %s" % text)
	while len(numbers) < 4:
		numbers.append(0)
	return tuple(numbers)


class TestList:
	"""The pages the suite's lists name for one version, in the lists' order."""

	def __init__(self, suite, version, slow):
		self.suite = suite
		self.version = version_key(version)
		self.slow = slow
		self.pages = []
		self.listed = set()

	def read(self):
		"""Returns the pages of 00_test_list.txt and of the lists it names."""
		self.read_list("00_test_list.txt", None, None, False, set())
		return self.pages

	def read_list(self, name, least, most, slow, above):
		"""Reads one list; least, most and slow are what the lines that led to it set."""
		if name in above:
			raise UsageError("the list %s includes itself" % name)
		try:
			with open(os.path.join(self.suite, name), encoding="utf-8", errors="replace") as stream:
				lines = stream.read().split("\n")
		except OSError as error:
			raise UsageError("cannot read the list %s: %s" % (name, error.strerror))
		for line in lines:
			line = line.strip()
			if line == "" or line.startswith("#") or line.startswith(";") or line.startswith("//"):
				continue
			self.read_line(name, line, least, most, slow, above)

	def read_line(self, name, line, least, most, slow, above):
		"""Reads one line of the list name: its options replace what was inherited, then a list or a page."""
		words = line.split()
		rest = []
		while words:
			word = words.pop(0)
			if word == "--slow":
				slow = True
			elif word in ("--min-version", "--max-version"):
				if not words:
					raise UsageError("%s: no version after %s" % (name, word))
				if word == "--min-version":
					least = words.pop(0)
				else:
					most = words.pop(0)
			elif word.startswith("--"):
				raise UsageError("%s: unknown option %s" % (name, word))
			else:
				rest.append(word)
		if not rest:
			return
		path = os.path.normpath(os.path.join(os.path.dirname(name), " ".join(rest)))
		if path.endswith(".txt"):
			self.read_list(path, least, most, slow, above | {name})
			return

		# The page runs when the version is within the line's (or the list's) bounds.
		if least is not None and version_key(least) > self.version:
			return
		if most is not None and version_key(most) < self.version:
			return
		if slow and not self.slow:
			return
		if path not in self.listed:
			self.listed.add(path)
			self.pages.append(path)


class SuiteHandler(http.server.BaseHTTPRequestHandler):
	"""Answers one request for a file of the suite or for the frame's page."""

	protocol_version = "HTTP/1.1"

	def log_message(self, format, *arguments):
		"""Nothing is logged."""

	def do_GET(self):
		self.answer(True)

	def do_HEAD(self):
		self.answer(False)

	def answer(self, body):
		"""Sends the file the path names, or the frame's page, with or without its bytes."""
		parts = urllib.parse.urlsplit(self.path)
		if parts.path == "/__frame":
			page = urllib.parse.parse_qs(parts.query).get("page", [""])[0]
			if self.server.file_of(page) is None:
				self.send_error(404)
				return
			self.send_bytes(200, TYPES[".html"], self.server.frame(page), {}, body)
			return

		path = self.server.file_of(urllib.parse.unquote(parts.path))
		if path is None:
			self.send_error(404)
			return
		with open(path, "rb") as stream:
			data = stream.read()
		kind = TYPES.get(os.path.splitext(path)[1].lower(), "application/octet-stream")
		self.send_range(kind, data, body)

	def send_range(self, kind, data, body):
		"""Sends data, or the one range of it that the request asks for."""
		asked = self.headers.get("Range", "")
		size = len(data)
		if not asked.startswith("bytes=") or "," in asked:
			self.send_bytes(200, kind, data, {}, body)
			return
		first, _, last = asked[6:].strip().partition("-")
		try:
			if first == "":
				start = max(size - int(last), 0)
				end = size - 1
			else:
				start = int(first)
				end = size - 1 if last == "" else min(int(last), size - 1)
		except ValueError:
			self.send_bytes(200, kind, data, {}, body)
			return
		if start >= size or start > end:
			self.send_bytes(416, kind, b"", {"Content-Range": "bytes */%d" % size}, body)
			return
		extra = {"Content-Range": "bytes %d-%d/%d" % (start, end, size)}
		self.send_bytes(206, kind, data[start:end + 1], extra, body)

	def send_bytes(self, status, kind, data, extra, body):
		"""Sends the status, the headers and, for a GET, the data."""
		self.send_response(status)
		self.send_header("Content-Type", kind)
		self.send_header("Content-Length", str(len(data)))
		self.send_header("Accept-Ranges", "bytes")
		self.send_header("Cache-Control", "no-store")
		for name, value in extra.items():
			self.send_header(name, value)
		self.end_headers()
		if body:
			self.wfile.write(data)


class Listener(http.server.ThreadingHTTPServer):
	"""One listening socket of the suite's server, over IPv4 or IPv6."""

	daemon_threads = True
	request_queue_size = 64

	def __init__(self, family, address, suite, webgl):
		self.address_family = family
		self.suite = suite
		self.webgl = webgl
		super().__init__(address, SuiteHandler)

	def handle_error(self, request, client_address):
		"""A browser that was stopped leaves connections behind: nothing is said of them."""

	def file_of(self, path):
		"""Returns the file of the suite that path names, or None when there is none or it is outside."""
		parts = path.split("/")
		if ".." in parts or "\0" in path:
			return None
		full = os.path.realpath(os.path.join(self.suite, *[part for part in parts if part not in ("", ".")]))
		if not full.startswith(self.suite + os.sep) or not os.path.isfile(full):
			return None
		return full

	def frame(self, page):
		"""Returns the frame's page for page."""
		names = ["webgl2"] if self.webgl == 2 else ["webgl", "experimental-webgl"]
		source = "/%s?webglVersion=%d&quiet=0" % (urllib.parse.quote(page), self.webgl)
		values = {"names": json.dumps(names), "source": json.dumps(source).replace("<", "\\u003c")}
		return (FRAME % values).encode("utf-8")


class SuiteServer:
	"""Serves the suite on the loopback addresses, so that 127.0.0.1 and localhost are two origins."""

	def __init__(self, suite, webgl):
		suite = os.path.realpath(suite)
		first = Listener(socket.AF_INET, ("127.0.0.1", 0), suite, webgl)
		self.port = first.server_address[1]
		self.listeners = [first]

		# localhost may name ::1 first: the same port there too, when the host has it.
		try:
			self.listeners.append(Listener(socket.AF_INET6, ("::1", self.port), suite, webgl))
		except OSError:
			pass
		for listener in self.listeners:
			threading.Thread(target=listener.serve_forever, daemon=True).start()

	def url(self, page):
		"""Returns the address of the frame's page for page."""
		return "http://127.0.0.1:%d/__frame?page=%s" % (self.port, urllib.parse.quote(page, safe=""))

	def close(self):
		for listener in self.listeners:
			listener.shutdown()
			listener.server_close()


class Reports:
	"""What one page's standard error has told so far."""

	def __init__(self):
		self.partial = b""
		self.tail = bytearray()
		self.passed = 0
		self.failed = 0
		self.skipped = 0
		self.message = ""
		self.ended = False

	def feed(self, chunk):
		"""Takes the next bytes of standard error, keeping the last of them for the log."""
		self.tail += chunk
		if len(self.tail) > 2 * LOG_LIMIT:
			del self.tail[:-LOG_LIMIT]
		lines = (self.partial + chunk).split(b"\n")
		self.partial = lines.pop()
		if len(self.partial) > LOG_LIMIT:
			self.partial = b""
		for line in lines:
			if line == b"console: CTS-END":
				self.ended = True
			elif line.startswith(b"console: CTS "):
				self.count(line[len(b"console: CTS "):])

	def count(self, text):
		"""Counts one report; a report that cannot be read is a failure."""
		try:
			success, skipped, message = json.loads(text.decode("utf-8", errors="replace"))
		except (ValueError, TypeError):
			success, skipped, message = False, False, "unreadable report"
		if skipped:
			self.skipped += 1
		elif success:
			self.passed += 1
		else:
			if self.failed == 0:
				self.message = str(message)
			self.failed += 1

	def result(self, status, timed_out):
		"""Returns the page's result; status is the process's own end, or None when it was stopped here."""
		if status is not None and status != 0:
			return "crash"
		if not self.ended:
			return "timeout" if timed_out else "empty"
		if self.failed:
			return "fail"
		if self.passed:
			return "pass"
		return "skip" if self.skipped else "empty"


def signal_group(process, number):
	"""Sends a signal to the process group this program started."""
	try:
		os.killpg(process.pid, number)
	except ProcessLookupError:
		pass


def stop_group(process):
	"""Ends the browser's group, gently first."""
	if process.poll() is not None:
		return
	signal_group(process, signal.SIGTERM)
	try:
		process.wait(AFTER_TERM)
	except subprocess.TimeoutExpired:
		signal_group(process, signal.SIGKILL)
		process.wait()


def follow(process, reports, limit, stop):
	"""Reads the process's standard error until the page is done, the process ends or the time is up.

	Returns the process's own exit status (None when it still ran) and whether the time was up, or None when
	the run is being interrupted.
	"""
	deadline = time.monotonic() + limit
	grace = None
	stream = process.stderr.fileno()
	open_stream = True
	while True:
		now = time.monotonic()
		if stop.is_set():
			return None
		if reports.ended and grace is None:
			grace = now + AFTER_END
		if grace is not None and now >= grace:
			return process.poll(), False
		if grace is None and now >= deadline:
			return process.poll(), True
		status = process.poll()
		if status is not None:
			# What it wrote before it ended is still in the pipe.
			while open_stream and select.select([stream], [], [], 0.1)[0]:
				chunk = os.read(stream, 65536)
				open_stream = chunk != b""
				reports.feed(chunk)
			return status, False
		if not open_stream:
			time.sleep(0.02)
		elif select.select([stream], [], [], 0.05)[0]:
			chunk = os.read(stream, 65536)
			open_stream = chunk != b""
			reports.feed(chunk)


class Runner:
	"""Runs the pages with a number of jobs and keeps results.tsv."""

	def __init__(self, options, server, out, header):
		self.options = options
		self.server = server
		self.out = out
		self.header = header
		self.rows = {}
		self.stop = threading.Event()
		self.lock = threading.Lock()
		self.queue = collections.deque()
		self.error = None
		self.done = 0
		self.total = 0

	def environment(self, job):
		"""Returns the browser's environment: the user's data of each job is under the output directory."""
		user = os.path.join(self.out, "user", "job-%d" % job)
		environment = dict(os.environ)
		for name, directory in (("HOME", "home"), ("XDG_DATA_HOME", "data"), ("XDG_CACHE_HOME", "cache"),
					("XDG_CONFIG_HOME", "config")):
			path = os.path.join(user, directory)
			os.makedirs(path, exist_ok=True)
			environment[name] = path
		environment["BROWSER_WEBGL"] = str(self.options.webgl)
		if "VK_DRIVER_FILES" not in environment and os.path.exists(SOFTWARE_VULKAN):
			environment["VK_DRIVER_FILES"] = SOFTWARE_VULKAN
		return environment

	def run_page(self, page, job, environment):
		"""Runs one page in a process of its own; returns its row, or None when interrupted."""
		settle = max(1, min(int(self.options.timeout * 1000), MOST_SETTLE))
		# --async: a view that reads every page at once has no loader for a frame's http page, so the page would never open.
		# --threads: the page runs on the view's own threads, as in the window, so that timers, workers and media are driven.
		command = [self.options.browser, "--threads", "--render", "--async", "--gpu-first", "--settle-ms=%d" % settle,
			   "--output=" + os.path.join(self.out, "job-%d.ppm" % job), "--width=800", "--height=600",
			   self.server.url(page)]
		reports = Reports()
		started = time.monotonic()
		process = subprocess.Popen(command, cwd=self.out, env=environment, stdin=subprocess.DEVNULL,
					   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, start_new_session=True)
		try:
			ending = follow(process, reports, self.options.timeout, self.stop)
		finally:
			stop_group(process)
			process.stderr.close()
		if ending is None:
			return None
		status, timed_out = ending
		result = reports.result(status, timed_out)
		message = reports.message
		if result == "crash" and message == "":
			message = "signal %s" % signal.Signals(-status).name if status < 0 else "exit %d" % status
		if result in LOGGED:
			name = page.replace("/", "_") + ".log"
			with open(os.path.join(self.out, "log", name), "wb") as stream:
				stream.write(bytes(reports.tail[-LOG_LIMIT:]))
		return Row(page, result, reports.passed, reports.failed, time.monotonic() - started, message)

	def work(self, job):
		"""One job: takes pages until there are none or the run stops."""
		try:
			environment = self.environment(job)
			while not self.stop.is_set():
				try:
					page = self.queue.popleft()
				except IndexError:
					break
				row = self.run_page(page, job, environment)
				if row is None:
					break
				self.record(row)
		except Exception as error:
			self.error = error
			self.stop.set()

	def record(self, row):
		"""Adds one page's row to results.tsv and says how it went."""
		with self.lock:
			self.rows[row.page] = row
			self.done += 1
			with open(os.path.join(self.out, "results.tsv"), "a", encoding="utf-8", errors="replace") as stream:
				stream.write(format_row(row))
			print("[%d/%d] %s %s (%.1f s)" % (self.done, self.total, row.result, row.page, row.seconds),
			      file=sys.stderr, flush=True)

	def write(self, order):
		"""Writes results.tsv whole, its rows in the order given (rows of other pages after them)."""
		ranks = {page: rank for rank, page in enumerate(order)}
		rows = sorted(self.rows.values(), key=lambda row: (ranks.get(row.page, len(ranks)), row.page))
		path = os.path.join(self.out, "results.tsv")
		with open(path + ".new", "w", encoding="utf-8", errors="replace") as stream:
			stream.write(self.header + "\n")
			stream.writelines(format_row(row) for row in rows)
		os.replace(path + ".new", path)

	def run(self, pages):
		"""Runs the pages; returns once every job ended."""
		self.queue.extend(pages)
		self.total = len(pages)
		jobs = [threading.Thread(target=self.work, args=(job,)) for job in range(self.options.jobs)]
		for job in jobs:
			job.start()

		# A short wait at a time, so that the signals reach this thread.
		while any(job.is_alive() for job in jobs):
			for job in jobs:
				job.join(0.1)


def format_row(row):
	"""Returns a row as a line of results.tsv."""
	message = row.message.replace("\t", " ").replace("\r", " ").replace("\n", " ")
	return "%s\t%s\t%d\t%d\t%.1f\t%s\n" % (row.page, row.result, row.passed, row.failed, row.seconds, message)


def read_results(path):
	"""Returns the first line of a results.tsv and its rows by page; lines that were cut short are left out."""
	rows = {}
	header = ""
	with open(path, encoding="utf-8", errors="replace") as stream:
		for line in stream:
			if line.startswith("#"):
				header = header or line.rstrip("\n")
				continue
			fields = line.rstrip("\n").split("\t")
			if not line.endswith("\n") or len(fields) != 6 or fields[1] not in RESULTS:
				continue
			try:
				rows[fields[0]] = Row(fields[0], fields[1], int(fields[2]), int(fields[3]), float(fields[4]),
						      fields[5])
			except ValueError:
				continue
	return header, rows


def summary(rows):
	"""Prints the counts of each group (the first two parts of a page's path), the total and the pass rate."""
	groups = collections.OrderedDict()
	for row in rows:
		group = "/".join(row.page.split("/")[:-1][:2]) or "."
		groups.setdefault(group, collections.Counter())[row.result] += 1
	total = collections.Counter()
	for counts in groups.values():
		total.update(counts)
	width = max([len(group) for group in groups] + [len("total")])
	line = "%-*s" + " %7s" * (len(RESULTS) + 1)
	print(line % ((width, "group") + RESULTS + ("pages",)))
	for group, counts in list(groups.items()) + [("total", total)]:
		values = tuple(counts[result] for result in RESULTS)
		print(line % ((width, group) + values + (sum(values),)))
	counted = sum(total.values()) - total["skip"]
	if counted:
		print("pass rate (skips left out): %.1f%% (%d of %d)" % (100.0 * total["pass"] / counted, total["pass"], counted))
	else:
		print("pass rate (skips left out): -")


def compare(before, rows, order, only):
	"""Prints how the rows differ from those of the baseline; returns the number of pages that broke."""
	current = {row.page: row for row in rows}
	listed = set(order)
	broken = []
	fixed = []
	new = []
	for page in [page for page in order if page in current]:
		if page not in before:
			new.append(page)
		elif before[page].result == "pass" and current[page].result != "pass":
			broken.append("%s (%s)" % (page, current[page].result))
		elif before[page].result != "pass" and current[page].result == "pass":
			fixed.append(page)

	# A page is gone when the lists (under --only) no longer name it; one outside the run's part is not.
	gone = sorted(page for page in before if page not in listed and (not only or page.startswith(tuple(only))))
	for name, pages in (("broken", broken), ("fixed", fixed), ("new", new), ("gone", gone)):
		print("%s: %d" % (name, len(pages)))
		for page in pages:
			print("  " + page)
	return len(broken)


def parse_shard(text):
	"""Returns K and N of --shard K/N."""
	first, _, second = text.partition("/")
	try:
		part, parts = int(first), int(second)
	except ValueError:
		raise UsageError("--shard wants K/N")
	if not 1 <= part <= parts:
		raise UsageError("--shard wants 1 <= K <= N")
	return part, parts


def parse_arguments(arguments):
	"""Reads the command line; a wrong one ends the program with status 2."""
	parser = argparse.ArgumentParser(prog="browser-webgl-conformance.py", allow_abbrev=False,
					 description="Runs the WebGL conformance pages in the headless browser.")
	parser.add_argument("--suite", required=True, help="the directory that holds the suite's 00_test_list.txt")
	parser.add_argument("--out", required=True, help="the directory the results are written to")
	parser.add_argument("--browser", default=os.path.join(ROOT, "build", "browser-linux", "bin", "browser"))
	parser.add_argument("--version", help="the suite's version (1.0.4, or 2.0.1 with --webgl 2)")
	parser.add_argument("--webgl", type=int, choices=(1, 2), help="the WebGL version (from --version)")
	parser.add_argument("--only", action="append", default=[], metavar="PREFIX", help="only pages under PREFIX")
	parser.add_argument("--jobs", type=int, default=2, help="pages run at once (1 to %d)" % MOST_JOBS)
	parser.add_argument("--timeout", type=float, default=60.0, help="seconds a page may take")
	parser.add_argument("--slow", action="store_true", help="run the pages the lists mark as slow too")
	parser.add_argument("--shard", metavar="K/N", help="every Nth page, from the Kth")
	parser.add_argument("--baseline", metavar="FILE.tsv", help="an earlier results.tsv to compare with")
	parser.add_argument("--resume", action="store_true", help="leave out the pages --out already has")
	options = parser.parse_args(arguments)
	if options.version is None:
		options.version = "2.0.1" if options.webgl == 2 else "1.0.4"
	if options.webgl is None:
		options.webgl = 2 if version_key(options.version)[0] >= 2 else 1
	if options.jobs < 1:
		raise UsageError("--jobs wants at least 1")
	if options.jobs > MOST_JOBS:
		print("note: --jobs %d is taken as %d" % (options.jobs, MOST_JOBS), file=sys.stderr)
		options.jobs = MOST_JOBS
	if not options.timeout > 0:
		raise UsageError("--timeout wants a number of seconds above 0")
	return options


def run(arguments):
	"""Carries the run out; returns the exit status."""
	options = parse_arguments(arguments)
	suite = os.path.realpath(options.suite)
	out = os.path.realpath(options.out)
	options.browser = os.path.abspath(options.browser)
	if not os.path.isfile(os.path.join(suite, "00_test_list.txt")):
		raise UsageError("no 00_test_list.txt in %s (--suite names the suite's sdk/tests)" % options.suite)
	if out == suite or out.startswith(suite + os.sep):
		raise UsageError("--out is inside the suite, which is not written to")
	if not os.path.isfile(options.browser) or not os.access(options.browser, os.X_OK):
		raise UsageError("no browser at %s (build it, or name it with --browser)" % options.browser)

	# The pages, narrowed by --only and then by --shard.
	order = TestList(suite, options.version, options.slow).read()
	if options.only:
		order = [page for page in order if page.startswith(tuple(options.only))]
	pages = order
	if options.shard is not None:
		part, parts = parse_shard(options.shard)
		pages = order[part - 1::parts]
	if not pages:
		raise UsageError("no page is selected")

	# The baseline is read before anything is written, as it may be the file the run writes.
	before = None
	if options.baseline is not None:
		try:
			before = read_results(options.baseline)[1]
		except OSError as error:
			raise UsageError("cannot read the baseline %s: %s" % (options.baseline, error.strerror))

	header = "# version=%s webgl=%d" % (options.version, options.webgl)
	results = os.path.join(out, "results.tsv")
	kept = {}
	try:
		os.makedirs(os.path.join(out, "log"), exist_ok=True)
		if options.resume and os.path.exists(results):
			old, kept = read_results(results)
			if old != header:
				raise UsageError("cannot resume: %s was made with '%s', not '%s'" % (results, old, header))
	except OSError as error:
		raise UsageError("cannot use %s: %s" % (options.out, error.strerror))

	server = SuiteServer(suite, options.webgl)
	runner = Runner(options, server, out, header)
	runner.rows.update(kept)
	runner.write(order)
	interrupted = []

	def interrupt(number, frame):
		interrupted.append(number)
		runner.stop.set()

	for number in (signal.SIGINT, signal.SIGTERM):
		signal.signal(number, interrupt)

	# The browsers are in sessions of their own, which a hangup does not reach; a run under nohup goes on.
	if signal.getsignal(signal.SIGHUP) != signal.SIG_IGN:
		signal.signal(signal.SIGHUP, interrupt)
	runner.run([page for page in pages if page not in kept])
	server.close()
	runner.write(order)
	if runner.error is not None:
		raise UsageError("the run stopped: %s" % runner.error)

	rows = [runner.rows[page] for page in pages if page in runner.rows]
	if interrupted:
		print("interrupted: %d of %d pages done; --resume runs the rest" % (len(rows), len(pages)))
		return 128 + interrupted[0]
	summary(rows)
	if before is not None and compare(before, rows, order, options.only):
		return 1
	return 0


def main():
	try:
		return run(sys.argv[1:])
	except UsageError as error:
		print("browser-webgl-conformance.py: %s" % error, file=sys.stderr)
		return 2


if __name__ == "__main__":
	sys.exit(main())
