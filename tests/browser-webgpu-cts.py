#!/usr/bin/env python3
"""Runs the WebGPU conformance suite (gpuweb/cts) in the headless browser, on the host.

 python3 tests/browser-webgpu-cts.py prepare --suite DIR --out BUILT
 python3 tests/browser-webgpu-cts.py run --built BUILT --out DIR [--only QUERY]... [--jobs N] [--timeout S]
     [--split] [--shard K/N] [--baseline FILE.tsv] [--resume] [--summary FILE.md] [--browser PATH]

DIR of --suite holds the suite's src/ (the suite is not part of this tree); nothing is written in it.
prepare turns its TypeScript into JavaScript with node and the host's Babel, copies its resources and
writes each suite's listing.js; a second run turns only what changed.

run takes the spec files of the listings (webgpu:* without --only; --only takes queries such as
'webgpu:api,validation,buffer,*' or 'webgpu:api,validation,buffer,create:size:*') and runs each in a
browser process of its own, served over http on the loopback interface.  --out receives results.tsv
(spec, case, result, milliseconds, reason), files.tsv (one line a query: done, timeout, crash or empty,
with its cases, those run and those not run), blocked.log (addresses outside this host a page asked
for) and log/ with the standard error of the files that did not finish.  The browser settles a page for
60 s at most, so a longer file ends there as a timeout; --split then runs each of its tests in a process
of its own.  --baseline compares with an earlier results.tsv and names the cases that broke, were
fixed, are new or are gone.

The exit status is 0 when the run finished, 1 when --baseline shows a broken case, 2 for wrong arguments
or environment (or a page that is not a secure context), and 128 plus the signal's number when the run
was interrupted.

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
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.parse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "tests", "browser-webgpu-cts")

# The results a case can have, in the order of the summary's columns, and how a file's run can end.
RESULTS = ("pass", "fail", "skip", "warn")
STATES = ("done", "timeout", "crash", "empty")

# Parts of the suite's src/ that a page does not need: the node tools and servers.
LEFT_OUT = ("common/tools/", "common/runtime/cmdline.ts", "common/runtime/server.ts")

# The most of a page's standard error that is kept, and of one line that is read, in bytes.
LOG_LIMIT = 1 << 20

# The most jobs at once, and the longest the browser settles a page, in milliseconds.
MOST_JOBS = 4
MOST_SETTLE = 60000

# How long the reports are still read once the page said it is done, and a stopped process is waited for, in seconds.
AFTER_END = 0.5
AFTER_TERM = 3.0

# The Vulkan driver used when the environment names none: Mesa's software one.
SOFTWARE_VULKAN = "/usr/share/vulkan/icd.d/lvp_icd.json"

TYPES = {
	".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8", ".json": "application/json",
	".txt": "text/plain; charset=utf-8", ".png": "image/png", ".jpg": "image/jpeg", ".gif": "image/gif",
	".webp": "image/webp", ".bmp": "image/bmp", ".ico": "image/x-icon", ".svg": "image/svg+xml",
	".avif": "image/avif", ".mp4": "video/mp4", ".webm": "video/webm",
}

# One unit of a run (a query of one spec file), one case's result and one unit's end.
Unit = collections.namedtuple("Unit", "query spec")
Row = collections.namedtuple("Row", "spec case result ms reason")
Record = collections.namedtuple("Record", "query spec state total done notrun seconds message")


class UsageError(Exception):
	"""An argument or a part of the environment that keeps the run from starting."""


def clean(text):
	"""Returns text fit for one field of a tab-separated line."""
	return str(text).replace("\t", " ").replace("\r", " ").replace("\n", " ")


def under(query, case):
	"""Tells whether the query holds the case."""
	return case.startswith(query[:-1]) if query.endswith("*") else case == query


# ---- prepare ----

def newer(destination, *sources):
	"""Tells whether destination exists and is no older than each source."""
	try:
		written = os.stat(destination).st_mtime
	except FileNotFoundError:
		return False
	return all(written >= os.stat(source).st_mtime for source in sources)


def write_listing(source, out, suite):
	"""Writes out/suite/listing.js as the suite's own gen_listings does, from the spec and README files."""
	top = os.path.join(source, suite)
	files = []
	for directory, _, names in os.walk(top):
		for name in names:
			if name.endswith(".spec.ts") or name == "README.txt":
				files.append(os.path.relpath(os.path.join(directory, name), top).replace(os.sep, "/"))
	entries = []
	for name in sorted(files):
		if name.endswith(".spec.ts"):
			entries.append({"file": name[:-len(".spec.ts")].split("/")})
		else:
			with open(os.path.join(top, name), encoding="utf-8") as stream:
				readme = stream.read().strip()
			entries.append({"file": name.split("/")[:-1], "readme": readme})
	text = "// AUTO-GENERATED - DO NOT EDIT. See tests/browser-webgpu-cts.py.\n\nexport const listing = %s;\n"
	text %= json.dumps(entries, indent=2, ensure_ascii=False)
	path = os.path.join(out, suite, "listing.js")
	try:
		with open(path, encoding="utf-8") as stream:
			if stream.read() == text:
				return
	except FileNotFoundError:
		pass
	os.makedirs(os.path.dirname(path), exist_ok=True)
	with open(path, "w", encoding="utf-8") as stream:
		stream.write(text)


def prepare(options):
	"""Carries out prepare; returns the exit status."""
	suite = os.path.realpath(options.suite)
	source = os.path.join(suite, "src")
	out = os.path.realpath(options.out)
	if not os.path.isfile(os.path.join(source, "common", "internal", "file_loader.ts")):
		raise UsageError("no src/common/internal/file_loader.ts in %s (--suite names the suite)" % options.suite)
	if os.path.commonpath([suite, out]) in (suite, out):
		raise UsageError("--out and the suite are one inside the other; the suite is not written to")

	# What to turn and what to copy.
	transformer = os.path.join(TOOL, "transform.js")
	turn = []
	kept = copied = 0
	listings = []
	for directory, _, names in os.walk(source):
		for name in sorted(names):
			full = os.path.join(directory, name)
			relative = os.path.relpath(full, source).replace(os.sep, "/")
			resource = relative.startswith("resources/")
			if not resource and (relative.startswith(LEFT_OUT) or relative.endswith(".d.ts")):
				continue
			if not resource and name == "listing.ts" and relative.count("/") == 1:
				listings.append(relative.split("/")[0])
				continue
			if not resource and name.endswith(".ts"):
				destination = os.path.join(out, relative[:-3] + ".js")
				if newer(destination, full, transformer):
					kept += 1
				else:
					turn.append((full, destination))
			elif resource or name.endswith(".js"):
				destination = os.path.join(out, relative)
				if not newer(destination, full):
					os.makedirs(os.path.dirname(destination), exist_ok=True)
					shutil.copy2(full, destination)
					copied += 1

	if turn:
		node = shutil.which("node")
		if node is None:
			raise UsageError("no node on this host")
		lines = "".join("%s\t%s\n" % pair for pair in turn)
		done = subprocess.run([node, transformer], input=lines, capture_output=True, text=True)
		if done.returncode != 0:
			sys.stderr.write(done.stdout + done.stderr)
			print("browser-webgpu-cts.py: files could not be turned into JavaScript", file=sys.stderr)
			return 2
	for name in listings:
		write_listing(source, out, name)
	print("prepare: turned %d, unchanged %d, copied %d, listings %s" %
	      (len(turn), kept, copied, " ".join(sorted(listings))))
	return 0


# ---- the units of a run ----

def read_listing(built, suite):
	"""Returns the spec files (as lists of path parts) of the suite's listing.js."""
	path = os.path.join(built, suite, "listing.js")
	try:
		with open(path, encoding="utf-8") as stream:
			text = stream.read()
		entries = json.loads(text[text.index("export const listing = ") + 23:text.rindex(";")])
	except (OSError, ValueError) as error:
		raise UsageError("cannot read the listing %s (run prepare): %s" % (path, error))
	return [entry["file"] for entry in entries if "readme" not in entry]


def select_units(built, queries):
	"""Returns the units the queries name, in the listings' order, and the specs of every listing."""
	suites = sorted(name for name in os.listdir(built) if os.path.isfile(os.path.join(built, name, "listing.js")))
	listings = {suite: read_listing(built, suite) for suite in suites}
	specs = {"%s/%s" % (suite, "/".join(parts)) for suite, files in listings.items() for parts in files}
	units = collections.OrderedDict()
	for query in queries or ["webgpu:*"]:
		pieces = query.split(":", 3)
		if len(pieces) < 2 or pieces[0] not in listings:
			raise UsageError("not a query of a listed suite (%s): %s" % (" ".join(suites), query))
		suite, wanted = pieces[0], [part for part in pieces[1].split(",") if part]
		whole_files = len(pieces) == 2
		if whole_files:
			if not wanted or wanted[-1] != "*":
				raise UsageError("a query of files ends with *: %s" % query)
			wanted.pop()
		found = False
		for parts in listings[suite]:
			if parts[:len(wanted)] != wanted or (not whole_files and parts != wanted):
				continue
			found = True
			spec = "%s/%s" % (suite, "/".join(parts))
			narrow = query if not whole_files else "%s:%s:*" % (suite, ",".join(parts))
			units[narrow] = Unit(narrow, spec)
		if not found:
			raise UsageError("no spec file for the query %s" % query)
	return list(units.values()), specs


# ---- the server ----

class Handler(http.server.BaseHTTPRequestHandler):
	"""Answers one request for a file of the built suite or for the runner page."""

	protocol_version = "HTTP/1.1"

	def log_message(self, format, *arguments):
		"""Nothing is logged."""

	def do_GET(self):
		self.answer(True)

	def do_HEAD(self):
		self.answer(False)

	def answer(self, body):
		host = urllib.parse.urlsplit("//" + self.headers.get("Host", "")).hostname
		parts = urllib.parse.urlsplit(self.path)
		if host not in ("127.0.0.1", "localhost", "::1") or parts.netloc:
			self.server.blocked(self.headers.get("Host", "") + " " + self.path)
			self.reply(404, "text/plain", b"", {}, body)
			return
		path = self.server.file_of(urllib.parse.unquote(parts.path))
		if path is None:
			self.reply(404, "text/plain", b"", {}, body)
			return
		with open(path, "rb") as stream:
			data = stream.read()
		kind = TYPES.get(os.path.splitext(path)[1].lower(), "application/octet-stream")
		asked = self.headers.get("Range", "")
		first, _, last = asked[6:].partition("-")
		if asked.startswith("bytes=") and first.isdigit() and (last.isdigit() or not last) and int(first) < len(data):
			start = int(first)
			end = min(int(last), len(data) - 1) if last else len(data) - 1
			extra = {"Content-Range": "bytes %d-%d/%d" % (start, end, len(data))}
			self.reply(206, kind, data[start:end + 1], extra, body)
			return
		self.reply(200, kind, data, {}, body)

	def reply(self, status, kind, data, extra, body):
		"""Sends the status, the headers (with the policy that keeps the page on this host) and the data."""
		port = self.server.server_address[1]
		policy = ("default-src 'self' 'unsafe-inline' 'unsafe-eval' data: blob: "
			  "http://127.0.0.1:%d http://localhost:%d" % (port, port))
		self.send_response(status)
		for name, value in [("Content-Type", kind), ("Content-Length", str(len(data))), ("Accept-Ranges", "bytes"),
				    ("Cache-Control", "no-store"), ("Content-Security-Policy", policy)] + list(extra.items()):
			self.send_header(name, value)
		self.end_headers()
		if body:
			self.wfile.write(data)


class Listener(http.server.ThreadingHTTPServer):
	"""One listening socket of the server, over IPv4 or IPv6."""

	daemon_threads = True
	request_queue_size = 64

	def __init__(self, family, address, built, blocked):
		self.address_family = family
		self.built = built
		self.blocked = blocked
		super().__init__(address, Handler)

	def handle_error(self, request, client_address):
		"""A browser that was stopped leaves connections behind: nothing is said of them."""

	def file_of(self, path):
		"""Returns the file that path names, or None when there is none or it is outside the built suite."""
		if path == "/__runner.html":
			return os.path.join(TOOL, "runner.html")
		parts = [part for part in path.split("/") if part not in ("", ".")]
		if ".." in parts or "\0" in path:
			return None
		full = os.path.realpath(os.path.join(self.built, *parts))
		if not full.startswith(self.built + os.sep) or not os.path.isfile(full):
			return None
		return full


def serve(built, blocked):
	"""Serves built on the loopback addresses, so that 127.0.0.1 and localhost are two origins."""
	first = Listener(socket.AF_INET, ("127.0.0.1", 0), built, blocked)
	listeners = [first]
	try:
		listeners.append(Listener(socket.AF_INET6, ("::1", first.server_address[1]), built, blocked))
	except OSError:
		pass
	for listener in listeners:
		threading.Thread(target=listener.serve_forever, daemon=True).start()
	return listeners


# ---- one page ----

class Reports:
	"""What one page's standard error has told so far."""

	def __init__(self):
		self.partial = b""
		self.tail = bytearray()
		self.cases = collections.OrderedDict()
		self.results = collections.OrderedDict()
		self.running = None
		self.blocked = []
		self.error = None
		self.insecure = False
		self.dropped = False
		self.ended = False

	def feed(self, chunk):
		"""Takes the next bytes of standard error, keeping the last of them for the log."""
		self.tail += chunk
		if len(self.tail) > 2 * LOG_LIMIT:
			del self.tail[:-LOG_LIMIT]
		lines = (self.partial + chunk).split(b"\n")
		self.partial = lines.pop()[:LOG_LIMIT]
		for line in lines:
			if line.startswith(b"console: CTS"):
				self.take(line[len(b"console: "):LOG_LIMIT].decode("utf-8", errors="replace"))
			elif line.endswith(b" console lines were dropped"):
				self.dropped = True

	def take(self, line):
		"""Takes one report of the runner page; one that cannot be read is left out."""
		name, _, text = line.partition(" ")
		if name == "CTS-END":
			self.ended = True
			return
		try:
			value = json.loads(text)
			if name == "CTS-CASES":
				self.cases.update(dict.fromkeys(value, True))
			elif name == "CTS-RUN":
				self.running = value
			elif name == "CTS":
				case, result, ms, reason = value
				self.results[case] = (result if result in RESULTS else "fail", int(ms), reason)
				self.running = None
			elif name == "CTS-BLOCKED":
				self.blocked.append(value)
			elif name == "CTS-ERROR":
				self.error = str(value).split("\n")[0]
			elif name == "CTS-INSECURE":
				self.insecure = True
		except (ValueError, TypeError):
			pass


def stop_group(process):
	"""Ends the browser's process group, which this program started, gently first."""
	for number in (signal.SIGTERM, signal.SIGKILL):
		if process.poll() is not None:
			return
		try:
			os.killpg(process.pid, number)
		except ProcessLookupError:
			pass
		try:
			process.wait(AFTER_TERM)
		except subprocess.TimeoutExpired:
			pass
	process.wait()


def follow(process, reports, limit, stop):
	"""Reads the standard error until the page is done, the process ends or the time is up.

	Returns the process's own exit status (None when it still ran), or False when the run is interrupted.
	"""
	deadline = time.monotonic() + limit
	grace = None
	stream = process.stderr.fileno()
	open_stream = True
	while True:
		now = time.monotonic()
		if stop.is_set():
			return False
		if (reports.ended or reports.error or reports.insecure) and grace is None:
			grace = now + AFTER_END
		status = process.poll()
		if status is not None or now >= (deadline if grace is None else grace):
			# What it wrote before this is still in the pipe.
			while open_stream and select.select([stream], [], [], 0.1)[0]:
				chunk = os.read(stream, 65536)
				open_stream = chunk != b""
				reports.feed(chunk)
			return status
		if not open_stream:
			time.sleep(0.02)
		elif select.select([stream], [], [], 0.05)[0]:
			chunk = os.read(stream, 65536)
			open_stream = chunk != b""
			reports.feed(chunk)


# ---- the run ----

class Runner:
	"""Runs the units with a number of jobs and keeps results.tsv and files.tsv."""

	def __init__(self, options, port, out):
		self.options = options
		self.port = port
		self.out = out
		self.rows = {}
		self.records = {}
		self.stop = threading.Event()
		self.lock = threading.Lock()
		self.queue = collections.deque()
		self.error = None
		self.total = 0

	def environment(self, job):
		"""Returns the browser's environment: the user's data of each job is under the output directory."""
		user = os.path.join(self.out, "user", "job-%d" % job)
		environment = dict(os.environ)
		for name, directory in (("HOME", "home"), ("XDG_DATA_HOME", "data"), ("XDG_CACHE_HOME", "cache"),
					("XDG_CONFIG_HOME", "config"), ("XDG_RUNTIME_DIR", "run")):
			path = os.path.join(user, directory)
			os.makedirs(path, mode=0o700, exist_ok=True)
			environment[name] = path
		environment["BROWSER_WEBGPU"] = "1"
		if "VK_DRIVER_FILES" not in environment and os.path.exists(SOFTWARE_VULKAN):
			environment["VK_DRIVER_FILES"] = SOFTWARE_VULKAN
		return environment

	def page(self, query, job, environment):
		"""Runs one query in a process of its own; returns (state, message, reports), or None when interrupted."""
		settle = max(1, min(int(self.options.timeout * 1000), MOST_SETTLE))
		url = "http://127.0.0.1:%d/__runner.html?q=%s" % (self.port, urllib.parse.quote(query, safe=""))
		command = [self.options.browser, "--threads", "--render", "--async", "--gpu-first", "--settle-ms=%d" % settle,
			   "--output=" + os.path.join(self.out, "job-%d.ppm" % job), "--width=200", "--height=120", url]
		reports = Reports()
		started = time.monotonic()
		process = subprocess.Popen(command, cwd=self.out, env=environment, stdin=subprocess.DEVNULL,
					   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, start_new_session=True)
		try:
			status = follow(process, reports, self.options.timeout, self.stop)
		finally:
			stop_group(process)
			process.stderr.close()
		if status is False:
			return None

		# The settle's end looks like an ordinary end (status 0, or 1 when work was still under way).
		late = time.monotonic() - started >= min(self.options.timeout, settle / 1000.0)
		message = ""
		if reports.ended:
			state = "done" if reports.cases else "empty"
			message = "" if reports.cases else "no case"
		elif reports.error is not None:
			state, message = "empty", reports.error
		elif status is not None and status != 0 and not (status == 1 and late):
			state = "crash"
			message = "signal %s" % signal.Signals(-status).name if status < 0 else "exit %d" % status
		else:
			state = "timeout" if late else "empty"
		if reports.dropped:
			message = (message + " (console lines were dropped)").strip()
		if state != "done" and reports.running is not None:
			message = (message + " at " + reports.running).strip()
		if state != "done":
			name = "".join(c if c.isalnum() or c in "._-" else "_" for c in query)[:200] + ".log"
			with open(os.path.join(self.out, "log", name), "wb") as stream:
				stream.write(bytes(reports.tail[-LOG_LIMIT:]))
		return state, message, reports

	def run_unit(self, unit, job, environment):
		"""Runs one unit (and with --split its tests after a timeout); returns False when interrupted."""
		started = time.monotonic()
		ending = self.page(unit.query, job, environment)
		if ending is None:
			return False
		state, message, reports = ending
		if reports.insecure:
			raise UsageError("the page is not a secure context, so WebGPU is hidden")
		cases, results, blocked = reports.cases, reports.results, reports.blocked
		if state == "timeout" and self.options.split and unit.query.count(":") == 2 and unit.query.endswith(":*"):
			tests = list(dict.fromkeys(":".join(case.split(":", 3)[:3]) + ":*" for case in cases))
			states = []
			for test in tests:
				ending = self.page(test, job, environment)
				if ending is None:
					return False
				states.append(ending[0])
				results.update(ending[2].results)
				blocked += ending[2].blocked
			if tests:
				missing = any(case not in results for case in cases)
				state = "crash" if "crash" in states else "timeout" if missing else "done"
				message = "split into %d tests" % len(tests)
		ran = sum(1 for case in cases if case in results)
		record = Record(unit.query, unit.spec, state, len(cases), ran, len(cases) - ran,
				time.monotonic() - started, clean(message))
		rows = [Row(unit.spec, clean(case), result, ms, clean(reason)) for case, (result, ms, reason) in results.items()]
		self.record(record, rows, blocked)
		return True

	def work(self, job):
		"""One job: takes units until there are none or the run stops."""
		try:
			environment = self.environment(job)
			while not self.stop.is_set():
				try:
					unit = self.queue.popleft()
				except IndexError:
					break
				if not self.run_unit(unit, job, environment):
					break
		except Exception as error:
			self.error = error
			self.stop.set()

	def blocked(self, what):
		"""Notes an address outside this host that a page asked for."""
		with self.lock:
			with open(os.path.join(self.out, "blocked.log"), "a", encoding="utf-8", errors="replace") as stream:
				stream.write(clean(what) + "\n")

	def record(self, record, rows, blocked):
		"""Adds one unit's rows and end to the files (the rows first: --resume trusts the units files.tsv has)."""
		for address in blocked:
			self.blocked(record.query + " " + str(address))
		with self.lock:
			self.records[record.query] = record
			for row in rows:
				self.rows[row.case] = row
			with open(os.path.join(self.out, "results.tsv"), "a", encoding="utf-8", errors="replace") as stream:
				stream.writelines(format_line(row) for row in rows)
			with open(os.path.join(self.out, "files.tsv"), "a", encoding="utf-8", errors="replace") as stream:
				stream.write(format_line(record))
			print("[%d/%d] %s %s: %d of %d cases (%.1f s)" % (len(self.records), self.total, record.state,
			      record.query, record.done, record.total, record.seconds), file=sys.stderr, flush=True)

	def write(self, units):
		"""Writes results.tsv and files.tsv whole, in the units' order."""
		ranks = {unit.spec: rank for rank, unit in enumerate(units)}
		rows = sorted(self.rows.values(), key=lambda row: ranks.get(row.spec, len(ranks)))
		order = {unit.query: rank for rank, unit in enumerate(units)}
		records = sorted(self.records.values(), key=lambda record: order.get(record.query, len(order)))
		for name, header, lines in (("results.tsv", "# spec\tcase\tresult\tms\treason", rows),
					    ("files.tsv", "# " + "\t".join(Record._fields), records)):
			path = os.path.join(self.out, name)
			with open(path + ".new", "w", encoding="utf-8", errors="replace") as stream:
				stream.write(header + "\n")
				stream.writelines(format_line(line) for line in lines)
			os.replace(path + ".new", path)

	def run(self, units):
		"""Runs the units; returns once every job ended."""
		self.queue.extend(units)
		self.total = len(self.records) + len(units)
		jobs = [threading.Thread(target=self.work, args=(job,)) for job in range(self.options.jobs)]
		for job in jobs:
			job.start()

		# A short wait at a time, so that the signals reach this thread.
		while any(job.is_alive() for job in jobs):
			for job in jobs:
				job.join(0.1)


def format_line(values):
	"""Returns a row or a record as a line of its file."""
	return "\t".join("%.1f" % value if isinstance(value, float) else str(value) for value in values) + "\n"


def read_lines(path, count):
	"""Returns the fields of the whole lines of a tab-separated file that have count of them."""
	with open(path, encoding="utf-8", errors="replace") as stream:
		for line in stream:
			fields = line.rstrip("\n").split("\t")
			if line.endswith("\n") and not line.startswith("#") and len(fields) == count:
				yield fields


def read_rows(path):
	"""Returns the rows of a results.tsv by case."""
	rows = {}
	for spec, case, result, ms, reason in read_lines(path, 5):
		if result in RESULTS and ms.lstrip("-").isdigit():
			rows[case] = Row(spec, case, result, int(ms), reason)
	return rows


def read_records(path):
	"""Returns the records of a files.tsv by query."""
	records = {}
	for fields in read_lines(path, len(Record._fields)):
		try:
			record = Record(fields[0], fields[1], fields[2], int(fields[3]), int(fields[4]), int(fields[5]),
					float(fields[6]), fields[7])
		except ValueError:
			continue
		if record.state in STATES:
			records[record.query] = record
	return records


def summary(units, rows, records, path):
	"""Prints (and with path writes as a table) the counts of each group, the first three parts of the specs' paths."""
	groups = collections.OrderedDict()
	for unit in units:
		group = "/".join(unit.spec.split("/")[:-1][:3]) or "."
		groups.setdefault(group, collections.Counter())
		record = records.get(unit.query)
		if record is not None:
			groups[group].update({record.state: 1, "not-run": record.notrun})
	for row in rows:
		group = "/".join(row.spec.split("/")[:-1][:3]) or "."
		groups.setdefault(group, collections.Counter())[row.result] += 1
	total = collections.Counter()
	for counts in groups.values():
		total.update(counts)
	titles = ["group"] + list(RESULTS) + ["not-run", "cases", "rate", "timeout", "crash", "empty"]
	table = []
	for group, counts in list(groups.items()) + [("total", total)]:
		cases = sum(counts[result] for result in RESULTS) + counts["not-run"]
		counted = cases - counts["skip"]
		rate = "%.1f%%" % (100.0 * counts["pass"] / counted) if counted else "-"
		table.append([group] + [str(counts[result]) for result in RESULTS] + [str(counts["not-run"]), str(cases), rate]
			     + [str(counts[state]) for state in ("timeout", "crash", "empty")])
	widths = [max(len(line[index]) for line in [titles] + table) for index in range(len(titles))]
	for line in [titles] + table:
		print("  ".join(("%-*s" if index == 0 else "%*s") % (widths[index], value) for index, value in enumerate(line)))
	print("(rate: pass of the cases that were not skipped; timeout, crash and empty count files)")
	if path is not None:
		with open(path, "w", encoding="utf-8") as stream:
			for line in [titles, ["---"] * len(titles)] + table:
				stream.write("| " + " | ".join(line) + " |\n")


def compare(before, rows, units, records, specs, queries):
	"""Prints how the rows differ from those of the baseline; returns the number of cases that broke."""
	by_spec = collections.defaultdict(list)
	for unit in units:
		by_spec[unit.spec].append(unit)
	names = collections.OrderedDict((name, []) for name in ("broken", "fixed", "new", "gone"))
	for case, row in rows.items():
		if case not in before:
			names["new"].append(case)
		elif before[case].result == "pass" and row.result != "pass":
			names["broken"].append("%s (%s)" % (case, row.result))
		elif before[case].result != "pass" and row.result == "pass":
			names["fixed"].append(case)

	# A case the run did not report: not run in a file that did not finish, or gone from a finished file or the listing.
	for case, row in before.items():
		if case in rows:
			continue
		holders = [unit for unit in by_spec.get(row.spec, []) if under(unit.query, case) and unit.query in records]
		if any(records[unit.query].state == "done" for unit in holders):
			names["gone"].append(case)
		elif holders and row.result == "pass":
			names["broken"].append("%s (not run)" % case)
		elif row.spec not in specs and (not queries or any(under(query, case) for query in queries)):
			names["gone"].append(case)
	for name, cases in names.items():
		print("%s: %d" % (name, len(cases)))
		for case in cases:
			print("  " + case)
	return len(names["broken"])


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


def run(options):
	"""Carries out run; returns the exit status."""
	built = os.path.realpath(options.built)
	out = os.path.realpath(options.out)
	options.browser = os.path.abspath(options.browser)
	if not os.path.isfile(os.path.join(built, "common", "internal", "file_loader.js")):
		raise UsageError("%s is not a built suite (run prepare)" % options.built)
	if not os.path.isfile(options.browser) or not os.access(options.browser, os.X_OK):
		raise UsageError("no browser at %s (build it, or name it with --browser)" % options.browser)
	if options.jobs < 1:
		raise UsageError("--jobs wants at least 1")
	options.jobs = min(options.jobs, MOST_JOBS)
	if not options.timeout > 0:
		raise UsageError("--timeout wants a number of seconds above 0")
	if options.timeout * 1000 > MOST_SETTLE:
		print("note: the browser settles a page for %d s at most; a longer file ends there" % (MOST_SETTLE // 1000),
		      file=sys.stderr)

	# The units, narrowed by --shard.
	units, specs = select_units(built, options.only)
	selected = units
	if options.shard is not None:
		part, parts = parse_shard(options.shard)
		selected = units[part - 1::parts]
	if not selected:
		raise UsageError("no spec file is selected")

	# The baseline is read before anything is written, as it may be the file the run writes.
	try:
		before = None if options.baseline is None else read_rows(options.baseline)
		os.makedirs(os.path.join(out, "log"), exist_ok=True)
		results, files = os.path.join(out, "results.tsv"), os.path.join(out, "files.tsv")
		kept_rows, kept_records = {}, {}
		if options.resume and os.path.exists(results) and os.path.exists(files):
			kept_rows, kept_records = read_rows(results), read_records(files)
		else:
			open(os.path.join(out, "blocked.log"), "w").close()
	except OSError as error:
		raise UsageError("cannot use %s: %s" % (error.filename, error.strerror))

	runner = Runner(options, 0, out)
	listeners = serve(built, runner.blocked)
	runner.port = listeners[0].server_address[1]
	runner.rows.update(kept_rows)
	runner.records.update(kept_records)
	runner.write(units)
	interrupted = []

	def interrupt(number, frame):
		interrupted.append(number)
		runner.stop.set()

	for number in (signal.SIGINT, signal.SIGTERM):
		signal.signal(number, interrupt)

	# The browsers are in sessions of their own, which a hangup does not reach; a run under nohup goes on.
	if signal.getsignal(signal.SIGHUP) != signal.SIG_IGN:
		signal.signal(signal.SIGHUP, interrupt)
	runner.run([unit for unit in selected if unit.query not in kept_records])
	for listener in listeners:
		listener.shutdown()
		listener.server_close()
	runner.write(units)
	if runner.error is not None:
		raise UsageError("the run stopped: %s" % runner.error)

	if interrupted:
		done = sum(1 for unit in selected if unit.query in runner.records)
		print("interrupted: %d of %d files done; --resume runs the rest" % (done, len(selected)))
		return 128 + interrupted[0]
	rows = collections.OrderedDict((case, row) for case, row in runner.rows.items()
				       if any(unit.spec == row.spec and under(unit.query, case) for unit in selected))
	summary(selected, rows.values(), runner.records, options.summary)
	with open(os.path.join(out, "blocked.log"), "a+", encoding="utf-8", errors="replace") as stream:
		stream.seek(0)
		refused = sum(1 for line in stream)
	if refused:
		print("refused addresses outside this host: %d (blocked.log)" % refused)
	if before is not None and compare(before, rows, selected, runner.records, specs, options.only):
		return 1
	return 0


def parse_arguments(arguments):
	"""Reads the command line; a wrong one ends the program with status 2."""
	parser = argparse.ArgumentParser(prog="browser-webgpu-cts.py", allow_abbrev=False,
					 description="Runs the WebGPU conformance suite in the headless browser.")
	commands = parser.add_subparsers(dest="command", required=True)
	made = commands.add_parser("prepare", allow_abbrev=False, help="turn the suite into JavaScript")
	made.add_argument("--suite", required=True, help="the directory that holds the suite's src/")
	made.add_argument("--out", required=True, help="the directory the built suite is written to")
	runs = commands.add_parser("run", allow_abbrev=False, help="run the built suite")
	runs.add_argument("--built", required=True, help="the directory prepare wrote")
	runs.add_argument("--out", required=True, help="the directory the results are written to")
	runs.add_argument("--browser", default=os.path.join(ROOT, "build", "browser-linux", "bin", "browser"))
	runs.add_argument("--only", action="append", default=[], metavar="QUERY", help="only this query")
	runs.add_argument("--jobs", type=int, default=2, help="files run at once (1 to %d)" % MOST_JOBS)
	runs.add_argument("--timeout", type=float, default=60.0, help="seconds a file may take")
	runs.add_argument("--split", action="store_true", help="run each test of a file that timed out on its own")
	runs.add_argument("--shard", metavar="K/N", help="every Nth file, from the Kth")
	runs.add_argument("--baseline", metavar="FILE.tsv", help="an earlier results.tsv to compare with")
	runs.add_argument("--resume", action="store_true", help="leave out the queries --out already has")
	runs.add_argument("--summary", metavar="FILE.md", help="write the summary as a table too")
	return parser.parse_args(arguments)


def main():
	try:
		options = parse_arguments(sys.argv[1:])
		return prepare(options) if options.command == "prepare" else run(options)
	except UsageError as error:
		print("browser-webgpu-cts.py: %s" % error, file=sys.stderr)
		return 2


if __name__ == "__main__":
	sys.exit(main())
