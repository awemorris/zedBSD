#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2027 Awe Morris
#
# SPDX-License-Identifier: Zlib
"""Publish and prune releases against a small S3 server in this process, with the builds ending out of order."""

import argparse
import contextlib
import importlib.util
import io
import json
import os
import sys
import tempfile
import threading
import unittest
import urllib.parse
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest import mock

TOP = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("r2", TOP / "mk/tools/release/r2.py")
r2 = importlib.util.module_from_spec(SPEC)
sys.dont_write_bytecode = True
SPEC.loader.exec_module(r2)


class Store:
    """The bucket: the objects with the number of the write that made them."""

    def __init__(self):
        self.objects = {}
        self.writes = 0
        self.refused = 0
        self.before_put = []


class Handler(BaseHTTPRequestHandler):
    """The part of S3 that r2.py uses, with conditional writes."""

    def log_message(self, *_):
        pass

    def answer(self, code, body=b"", etag=None):
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        if etag:
            self.send_header("ETag", etag)
        self.end_headers()
        self.wfile.write(body)

    def key(self):
        path = urllib.parse.urlparse(self.path).path
        return urllib.parse.unquote(path).split("/", 2)[2] if path.count("/") > 1 else ""

    def do_GET(self):
        store = self.server.store
        if not self.key():
            rows = "".join(
                f"<Contents><Key>{key}</Key><LastModified>{modified}</LastModified></Contents>"
                for key, (_, _, modified) in sorted(store.objects.items())
            )
            self.answer(200, f"<ListBucketResult>{rows}<IsTruncated>false</IsTruncated></ListBucketResult>".encode())
            return
        found = store.objects.get(self.key())
        if found is None:
            self.answer(404, b"<Error><Code>NoSuchKey</Code></Error>")
        else:
            self.answer(200, found[0], found[1])

    def do_PUT(self):
        store = self.server.store
        body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        key = self.key()
        if key == "releases.json" and store.before_put:
            store.before_put.pop(0)()
        found = store.objects.get(key)
        wanted = self.headers.get("If-Match")
        if (wanted and (found is None or found[1] != wanted)) or (self.headers.get("If-None-Match") == "*" and found):
            store.refused += 1
            self.answer(412, b"<Error><Code>PreconditionFailed</Code></Error>")
            return
        put(store, key, body)
        self.answer(200, b"", store.objects[key][1])

    def do_DELETE(self):
        self.server.store.objects.pop(self.key(), None)
        self.answer(204)


def put(store, key, body, age=timedelta(0)):
    store.writes += 1
    modified = (datetime.now(timezone.utc) - age).strftime("%Y-%m-%dT%H:%M:%SZ")
    store.objects[key] = (body, f'"{store.writes}"', modified)


class ReleaseTest(unittest.TestCase):
    def setUp(self):
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.store = self.server.store = Store()
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.enterContext(mock.patch.dict(os.environ, {
            "R2_ACCESS_KEY_ID": "id", "R2_SECRET_ACCESS_KEY": "secret",
            "R2_ENDPOINT": f"http://127.0.0.1:{self.server.server_address[1]}", "R2_BUCKET": "bucket",
            "R2_PUBLIC_URL": "http://public"}))
        self.enterContext(mock.patch("time.sleep"))
        self.directory = self.enterContext(tempfile.TemporaryDirectory())
        self.file = Path(self.directory) / "zedbsd-kernel-x86_64.tar"
        self.file.write_bytes(b"kernel")

    def run_tool(self, *arguments, stdin=""):
        out = io.StringIO()
        with mock.patch.object(sys, "argv", ["r2.py", *arguments]), mock.patch.object(sys, "stdin", io.StringIO(stdin)):
            with contextlib.redirect_stdout(out):
                self.assertEqual(r2.main(), 0)
        return out.getvalue()

    def publish(self, tag, time, prerelease=True):
        self.run_tool("publish-release", "--tag", tag, "--commit-time", time,
                      *(["--prerelease"] if prerelease else []), str(self.file))

    def prune(self, github):
        path = Path(self.directory) / "github.json"
        path.write_text(json.dumps(github))
        self.run_tool("prune", "--github", str(path))

    def releases(self):
        return json.loads(self.store.objects["releases.json"][0])

    def tags(self):
        return [release["tag_name"] for release in self.releases()]

    @staticmethod
    def github(*rows):
        return [{"tagName": tag, "isPrerelease": pre, "publishedAt": time} for tag, pre, time in rows]

    def test_older_commit_ends_later(self):
        self.publish("nightly-1822", "2027-01-01T03:37:01+09:00")
        self.publish("nightly-1821", "2027-01-01T03:36:39+09:00")
        self.assertEqual(self.tags(), ["nightly-1822", "nightly-1821"])
        self.assertEqual(self.releases()[0]["published_at"], "2026-12-31T18:37:01Z")

    def test_two_older_builds_end_later(self):
        self.publish("nightly-1822", "2027-01-01T03:37:01+09:00")
        github = [("nightly-1822", True, "2026-12-31T18:46:31Z")]
        for tag, time, ended in (("nightly-1821", "2027-01-01T03:36:39+09:00", "2026-12-31T18:47:41Z"),
                                 ("nightly-1820", "2027-01-01T03:36:02+09:00", "2026-12-31T18:49:00Z")):
            self.publish(tag, time)
            github.append((tag, True, ended))
        old = self.run_tool("old-tags", stdin=json.dumps(self.github(*github))).split()
        self.assertEqual(old, ["nightly-1820"])
        self.prune(self.github(*github))
        self.assertEqual(self.tags(), ["nightly-1822", "nightly-1821"])
        self.assertIn("releases/nightly-1822/" + self.file.name, self.store.objects)
        self.assertIn("releases/nightly-1821/" + self.file.name, self.store.objects)

    def test_prune_deletes_old_files_only(self):
        for number in range(1, 5):
            self.publish(f"nightly-{number + 8}", f"2027-01-01T00:0{number}:00Z")
        for key in list(self.store.objects):
            if key != "releases.json":
                put(self.store, key, b"kernel", timedelta(hours=1))
        self.publish("r2701-uat-38", "2027-01-01T00:00:30Z", prerelease=False)
        github = [(f"nightly-{n}", True, "2027-01-01T01:00:00Z") for n in (10, 11, 12)]
        self.prune(self.github(("nightly-9", False, "2027-01-01T01:00:00Z"), *github))
        self.assertEqual(self.tags(), ["nightly-12", "nightly-11", "nightly-9", "r2701-uat-38"])
        kept = sorted(key.split("/")[1] for key in self.store.objects if key != "releases.json")
        self.assertEqual(kept, ["nightly-11", "nightly-12", "nightly-9", "r2701-uat-38"])

    def test_list_changes_between_read_and_write(self):
        self.publish("nightly-1", "2027-01-01T00:01:00Z")

        def other(tag, time):
            releases = self.releases() + [{"tag_name": tag, "published_at": time, "assets": []}]
            put(self.store, "releases.json", json.dumps(releases).encode())

        self.store.before_put = [lambda: other("nightly-2", "2027-01-01T00:02:00Z"),
                                 lambda: other("nightly-3", "2027-01-01T00:03:00Z")]
        self.publish("nightly-4", "2027-01-01T00:04:00Z")
        self.assertEqual(self.tags(), ["nightly-4", "nightly-3", "nightly-2", "nightly-1"])
        self.assertEqual(self.store.refused, 2)

        # The pruning keeps the release that another run adds meanwhile.
        self.store.before_put = [lambda: other("nightly-5", "2027-01-01T00:05:00Z")]
        self.prune(self.github(("nightly-4", True, "2027-01-01T01:00:00Z")))
        self.assertEqual(self.tags(), ["nightly-5", "nightly-4"])

    def test_first_list_made_by_another_run(self):
        self.store.before_put = [lambda: put(self.store, "releases.json", json.dumps(
            [{"tag_name": "nightly-2", "published_at": "2027-01-01T00:02:00Z"}]).encode())]
        self.publish("nightly-1", "2027-01-01T00:01:00Z")
        self.assertEqual(self.tags(), ["nightly-2", "nightly-1"])

    def test_gives_up_without_writing(self):
        self.publish("nightly-1", "2027-01-01T00:01:00Z")
        self.store.before_put = [lambda: put(self.store, "releases.json", self.store.objects["releases.json"][0])] * 99
        with self.assertRaises(SystemExit):
            self.publish("nightly-2", "2027-01-01T00:02:00Z")
        self.assertEqual(self.tags(), ["nightly-1"])

    def test_uat_is_not_newer_than_a_later_commit(self):
        # The nightly's commit is after the UAT release's; the UAT release is published last.
        self.publish("nightly-1830", "2027-01-01T12:10:00+09:00")
        self.publish("r2701-uat-39", "2027-01-01T12:00:00+09:00", prerelease=False)
        self.assertEqual(self.tags(), ["nightly-1830", "r2701-uat-39"])

    def test_commit_time(self):
        self.assertEqual(r2.commit_time("2027-01-01T00:30:00Z"), "2027-01-01T00:30:00Z")
        for text in ("", "yesterday", "2027-01-01T00:30:00"):
            with self.assertRaises(argparse.ArgumentTypeError):
                r2.commit_time(text)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.run_tool("publish-release", "--tag", "nightly-1", str(self.file))


if __name__ == "__main__":
    unittest.main()
