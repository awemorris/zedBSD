#!/usr/bin/env python3

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Fetches the packages an image is made with, and what they need, into a cache.

  image-packages-fetch.py --repo URL --arch ARCH --cache DIR [--offline] NAME...

The repository's directory for the machine, URL/ARCH/, holds the INDEX (one
line a package) and the package files the INDEX names, as sysinst(8) reads
them.  This copies the INDEX and the files of the named packages and of the
packages they need (the depends field, followed to any depth) into
DIR/ARCH/, in the layout a "file://DIR" repository of sysinst has, so that sysinst
can install from DIR without a network.  Each file is accepted only when its
size and SHA-256 are the INDEX's; a file that is in the cache already and
matches is not fetched again.  With --offline nothing is fetched: the cache's
INDEX and files are used as they are, and one that is missing or damaged is
an error.

An INDEX line has at least nine fields separated by vertical bars (the fields
after the tenth are not read):

  name|version|origin|comment|depends|file|size|sha256|abi[|base-abi]

The exit status is 0 when every package is in the cache, 1 otherwise.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import sys
import urllib.error
import urllib.request

# The most an INDEX and a package file may be, as sysinst(8) takes them.
INDEX_MAX = 8 * 1024 * 1024
PACKAGE_MAX = 0xC0000000

# The fields an INDEX line has at least, and the ones this tool reads.
FIELDS_MIN = 9

# How many times a transfer is tried, and how long it may be silent.
ATTEMPTS = 3
TIMEOUT_SECONDS = 60
CHUNK = 1 << 20

NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]{0,62}$")
FILE_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]*\.(tar\.gz|tgz)$")
SHA_RE = re.compile(r"^[0-9a-fA-F]{64}$")


class FetchError(Exception):
    """A failure that is reported in a line and ends the run."""


def fail(message: str) -> None:
    raise FetchError(message)


def parse_index(text: str, where: str) -> dict:
    """Reads an INDEX into {name: entry}; one with a bad line is refused whole."""
    index = {}
    for number, line in enumerate(text.split("\n"), 1):
        line = line.rstrip("\r")
        if not line:
            continue
        if any(ord(c) < 0x20 or ord(c) == 0x7F for c in line):
            fail("%s: line %d: a control character" % (where, number))
        field = line.split("|")
        if len(field) < FIELDS_MIN:
            fail("%s: line %d: %d fields, not %d or more" % (where, number, len(field), FIELDS_MIN))
        name, version, _origin, _comment, depends, file, size, digest, abi = field[:9]
        if not NAME_RE.match(name):
            fail("%s: line %d: '%s' is not a package name" % (where, number, name))
        if name in index:
            fail("%s: line %d: %s is given twice" % (where, number, name))
        for word in depends.split():
            if not NAME_RE.match(word):
                fail("%s: line %d: %s: depends has a word that is not a package name" % (where, number, name))
        if not FILE_RE.match(file):
            fail("%s: line %d: %s: bad file name '%s'" % (where, number, name, file))
        if not size.isascii() or not size.isdigit() or not 0 < int(size) <= PACKAGE_MAX:
            fail("%s: line %d: %s: bad size" % (where, number, name))
        if not SHA_RE.match(digest):
            fail("%s: line %d: %s: bad sha256" % (where, number, name))
        if not abi:
            fail("%s: line %d: %s: no abi" % (where, number, name))
        index[name] = {
            "name": name,
            "version": version,
            "depends": depends.split(),
            "file": file,
            "size": int(size),
            "sha256": digest.lower(),
        }
    return index


def closure(index: dict, names: list) -> list:
    """The packages to fetch: the names and what they need, each after what it needs."""
    order = []
    state = {}

    def visit(name: str, chain: list) -> None:
        if state.get(name) == "done":
            return
        if state.get(name) == "visiting":
            fail("a cycle among the packages' needs: %s" % " -> ".join(chain[chain.index(name):] + [name]))
        if name not in index:
            if chain:
                fail("%s needs %s, which the repository does not have" % (chain[-1], name))
            fail("%s is not in the repository's INDEX" % name)
        state[name] = "visiting"
        for need in index[name]["depends"]:
            visit(need, chain + [name])
        state[name] = "done"
        order.append(name)

    for name in names:
        visit(name, [])
    return order


def sha256_of(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        while True:
            block = handle.read(CHUNK)
            if not block:
                break
            digest.update(block)
    return digest.hexdigest()


def download(url: str, path: str, limit: int) -> None:
    """Copies url to path (a file made new), refusing more than limit bytes."""
    request = urllib.request.Request(url, headers={"User-Agent": "zedbsd-image-packages/1"})
    last = None
    for _attempt in range(ATTEMPTS):
        try:
            with urllib.request.urlopen(request, timeout=TIMEOUT_SECONDS) as response, open(path, "wb") as out:
                total = 0
                while True:
                    block = response.read(CHUNK)
                    if not block:
                        break
                    total += len(block)
                    if total > limit:
                        fail("%s: more than %d bytes" % (url, limit))
                    out.write(block)
            return
        except FetchError:
            raise
        except urllib.error.HTTPError as error:
            # An answer that says no is not going to change.
            fail("%s: %s" % (url, error))
        except (urllib.error.URLError, OSError) as error:
            last = error
    fail("%s: %s (try IMAGE_PACKAGES_OFFLINE=yes with the files in the cache)" % (url, last))


def file_matches(path: str, size: int, digest: str) -> bool:
    try:
        if os.path.getsize(path) != size:
            return False
        return sha256_of(path) == digest
    except OSError:
        return False


def load_index(repo: str, arch: str, directory: str, offline: bool) -> dict:
    final = os.path.join(directory, "INDEX")
    if not offline:
        part = final + ".part"
        download("%s/%s/INDEX" % (repo, arch), part, INDEX_MAX)
        with open(part, "rb") as handle:
            text = handle.read().decode("utf-8", "strict")
        index = parse_index(text, "%s/%s/INDEX" % (repo, arch))
        os.replace(part, final)
        return index
    if not os.path.isfile(final):
        fail("%s: no INDEX in the cache (offline)" % directory)
    with open(final, "rb") as handle:
        text = handle.read().decode("utf-8", "strict")
    return parse_index(text, final)


def run(arguments: argparse.Namespace) -> None:
    repo = arguments.repo.rstrip("/")
    directory = os.path.join(arguments.cache, arguments.arch)
    os.makedirs(directory, exist_ok=True)
    for name in arguments.names:
        if not NAME_RE.match(name):
            fail("'%s' is not a package name" % name)

    index = load_index(repo, arguments.arch, directory, arguments.offline)
    for name in closure(index, arguments.names):
        entry = index[name]
        path = os.path.join(directory, entry["file"])
        if file_matches(path, entry["size"], entry["sha256"]):
            print("image-packages: %s-%s: cached" % (name, entry["version"]))
            continue
        if arguments.offline:
            fail("%s: not in the cache, or its size or SHA-256 is not the INDEX's (offline)" % path)
        part = path + ".part"
        download("%s/%s/%s" % (repo, arguments.arch, entry["file"]), part, entry["size"])
        if not file_matches(part, entry["size"], entry["sha256"]):
            os.unlink(part)
            fail("%s: the size or SHA-256 is not the INDEX's; the file was refused" % entry["file"])
        os.replace(part, path)
        print("image-packages: %s-%s: fetched" % (name, entry["version"]))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--repo", required=True)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--cache", required=True)
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("names", nargs="+")
    arguments = parser.parse_args()
    try:
        run(arguments)
    except FetchError as error:
        print("image-packages-fetch: %s" % error, file=sys.stderr)
        return 1
    except (OSError, UnicodeDecodeError) as error:
        print("image-packages-fetch: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
