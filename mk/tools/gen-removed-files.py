#!/usr/bin/env python3
"""Makes a list of removed files, for `sysinst prune-moved`, from the records of packages.

usage: gen-removed-files.py --base BUILD [--base-owned PKG[,PKG...]]
           [--note TEXT]... [--source-map FROM=TO]... [--merge FILE]...
           --packages PKG[,PKG...] --out FILE BUILD [BUILD...]

Each BUILD is a build directory of a tree that still had the packages; the
rootfs records of a package are BUILD/packages/PKG/rootfs-files (--file,
--subtree and --mode items) and BUILD/packages/PKG/rootfs-links (PATH=TARGET).
Every file the records put in the root gets one line "DEST SHA256" per
distinct content found in the BUILDs (a symbolic link: "DEST link:TARGET"),
and every directory they imply gets "DIR dir".

--base BUILD names the build whose rootfs/ is the current base system: a path
that rootfs also has (and that no package of --base-owned put there) is
shipped by the release itself and is left out, and so is a directory that holds
base content.  The BUILD's rootfs may still hold packages that were dropped
since (--base-owned): their paths do not count as base.  --base may be given
more than once; a path that any of the base roots has is left out.

--source-map FROM=TO replaces the prefix FROM of a source path in the records
with TO (it may be given more than once), for a source that has moved since
the build was made.

--merge FILE adds the lines of an earlier list (it may be given more than once),
so a version of a file that no build can make again stays on the list.

A program may hold the path it was built in, so the copy in a published release
can differ from every local BUILD.  When a package leaves the base system, also
take the checksums of its files from the system archives of the releases that
had it (the CI artifacts expire), and give them with --merge.

--packages lists the packages in the order a path is attributed in.  --note
adds a comment line to the top of FILE (it is written after "# ").  A summary
of the counts goes to standard error.
"""
import argparse
import hashlib
import os
import sys

HEADER = """\
# Files that an earlier release put in the root and the release no longer has.
# Each line is a path, a space and the SHA-256 of one stock version of the
# file, so `sysinst prune-moved` removes only a file that is still the one that
# was installed; a symbolic link is "PATH link:TARGET", and a directory the
# files leave behind is "PATH dir" (removed when empty).  A path may have
# several lines, one per stock version.  Lines that start with # and empty
# lines are ignored.
"""


def read_items(path):
    """The whitespace-separated items of a record, or [] when it is absent."""
    try:
        with open(path) as handle:
            return handle.read().split()
    except FileNotFoundError:
        return []


def sha256_of(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


SOURCE_MAPS = []


def mapped(source):
    """A source path with the first matching --source-map prefix replaced."""
    for old, new in SOURCE_MAPS:
        if source == old or source.startswith(old + "/"):
            return new + source[len(old):]
    return source


def package_entries(build, package):
    """Yields (kind, dest, value) of one package of one build.

    kind is "file" (value = sha256), "link" (value = target) or "dir"
    (value = None).  Source files that are links are followed, as the image
    build copies the content; a link inside a subtree stays a link.
    """
    base = os.path.join(build, "packages", package)
    items = read_items(os.path.join(base, "rootfs-files"))
    index = 0
    while index < len(items):
        option = items[index]
        if option == "--mode":
            index += 2
            continue
        if option not in ("--file", "--subtree"):
            raise SystemExit("%s: unknown item %s" % (base, option))
        dest, source = items[index + 1].split("=", 1)
        source = mapped(source)
        index += 2
        if option == "--file":
            if not os.path.exists(source):
                raise SystemExit("%s: missing source %s" % (base, source))
            yield ("file", dest, sha256_of(source))
            continue
        yield ("dir", dest, None)
        for directory, names, files in os.walk(source):
            relative = os.path.relpath(directory, source)
            where = dest if relative == "." else dest + "/" + relative
            for name in sorted(names):
                full = os.path.join(directory, name)
                if os.path.islink(full):
                    yield ("link", where + "/" + name, os.readlink(full))
                else:
                    yield ("dir", where + "/" + name, None)
            for name in sorted(files):
                full = os.path.join(directory, name)
                if os.path.islink(full):
                    yield ("link", where + "/" + name, os.readlink(full))
                else:
                    yield ("file", where + "/" + name, sha256_of(full))
    for item in read_items(os.path.join(base, "rootfs-links")):
        dest, target = item.split("=", 1)
        yield ("link", dest, target)


def ancestors(path):
    """Every directory above a path, shortest first (not "/")."""
    parts = path.split("/")[1:-1]
    for count in range(1, len(parts) + 1):
        yield "/" + "/".join(parts[:count])


def base_sets(build, owned_packages):
    """(files and links of the base rootfs, directories holding base content)."""
    owned = set()
    owned_dirs = set()
    for package in owned_packages:
        for kind, dest, _ in package_entries(build, package):
            if kind == "dir":
                owned_dirs.add(dest)
            else:
                owned.add(dest)
            for parent in ancestors(dest):
                owned_dirs.add(parent)
    root = os.path.join(build, "rootfs")
    files = set()
    base_dirs = set()
    for directory, names, entries in os.walk(root):
        relative = os.path.relpath(directory, root)
        where = "" if relative == "." else "/" + relative
        for name in entries:
            path = where + "/" + name
            if path in owned:
                continue
            files.add(path)
            for parent in ancestors(path):
                base_dirs.add(parent)
        for name in names:
            full = os.path.join(directory, name)
            path = where + "/" + name
            if os.path.islink(full):
                # A link to a directory counts as a file of the base.
                if path not in owned:
                    files.add(path)
                    for parent in ancestors(path):
                        base_dirs.add(parent)
                continue
            if path in owned or path in owned_dirs:
                continue
            if not os.listdir(full):
                base_dirs.add(path)
                for parent in ancestors(path):
                    base_dirs.add(parent)
    return files, base_dirs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", action="append", required=True)
    parser.add_argument("--base-owned", default="")
    parser.add_argument("--note", action="append", default=[])
    parser.add_argument("--source-map", action="append", default=[])
    parser.add_argument("--merge", action="append", default=[])
    parser.add_argument("--packages", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("builds", nargs="+")
    args = parser.parse_args()

    for item in args.source_map:
        SOURCE_MAPS.append(tuple(item.split("=", 1)))
    packages = args.packages.split(",")
    owned = [p for p in args.base_owned.split(",") if p]
    base_files = set()
    base_dirs = set()
    for base in args.base:
        files, directories = base_sets(base, owned)
        base_files |= files
        base_dirs |= directories

    lines = {}      # (path, kind, value) -> package that first had it
    counts = {}
    for package in packages:
        counts[package] = {"file": set(), "link": set(), "dir": set(),
                           "lines": 0, "excluded": set()}
    seen_path_owner = {}
    for package in packages:
        for build in args.builds:
            for kind, dest, value in package_entries(build, package):
                if kind == "dir":
                    if dest in base_dirs:
                        continue
                    for parent in list(ancestors(dest)) + [dest]:
                        if parent in base_dirs:
                            continue
                        owner = seen_path_owner.setdefault(("dir", parent), package)
                        if owner == package:
                            counts[package]["dir"].add(parent)
                            lines[(parent, "dir", "dir")] = package
                    continue
                if dest in base_files:
                    counts[package]["excluded"].add(dest)
                    continue
                owner = seen_path_owner.setdefault(("path", dest), package)
                if owner != package:
                    continue
                counts[package][kind].add(dest)
                lines[(dest, kind, value)] = package
                for parent in ancestors(dest):
                    if parent in base_dirs:
                        continue
                    pown = seen_path_owner.setdefault(("dir", parent), package)
                    if pown == package:
                        counts[package]["dir"].add(parent)
                        lines[(parent, "dir", "dir")] = package

    out = []
    for (path, kind, value) in lines:
        if kind == "file":
            out.append("%s %s" % (path, value))
        elif kind == "link":
            out.append("%s link:%s" % (path, value))
        else:
            out.append("%s dir" % path)
    for name in args.merge:
        with open(name) as handle:
            for text in handle.read().splitlines():
                if text and not text.startswith("#"):
                    out.append(text)
    out = sorted(set(out), key=lambda text: text.encode())
    with open(args.out, "w") as handle:
        for note in args.note:
            handle.write("# %s\n" % note)
        handle.write(HEADER)
        for text in out:
            handle.write(text + "\n")

    for package in packages:
        count = counts[package]
        shas = sum(1 for key, owner in lines.items()
                   if owner == package and key[1] == "file")
        sys.stderr.write(
            "%s: %d files (%d sha lines), %d links, %d dirs, %d left out (base ships them)\n"
            % (package, len(count["file"]), shas, len(count["link"]),
               len(count["dir"]), len(count["excluded"])))
    sys.stderr.write("total: %d lines in %s\n" % (len(out), args.out))


main()
