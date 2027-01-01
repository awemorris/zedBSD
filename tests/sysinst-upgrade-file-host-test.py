"""Host test of sysinst upgrade with a package file (see the .sh file).

usage: sysinst-upgrade-file-host-test.py SYSINST WORKDIR
Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
"""
import hashlib
import io
import os
import platform
import subprocess
import sys
import tarfile

SYSINST = sys.argv[1]
WORK = sys.argv[2]
failures = 0


def check(name, condition, detail=""):
    """Reports one check."""
    global failures
    if condition:
        print("PASS: " + name)
    else:
        failures += 1
        print("FAIL: " + name + ": " + detail.strip())


def package(name, version, files):
    """Makes a package file of the files and returns its path."""
    major = platform.release().split(".")[0]
    manifest = "".join("f\t%s\t644\t%s\n" % (path, hashlib.sha256(files[path]).hexdigest()) for path in sorted(files))
    meta = ("name=%s\nversion=%s\norigin=test/%s\narch=%s\nabi=zedbsd:%s\nprefix=/usr/local\ncomment=Test\n"
            "www=https://example.org/\nlicense=Zlib\ndepends=\nflatsize=%d\n"
            % (name, version, name, platform.machine(), major, sum(len(text) for text in files.values())))
    path = "%s/%s-%s.tar.gz" % (WORK, name, version)
    members = [("+META", meta.encode()), ("+MANIFEST", manifest.encode())]
    members += [(directory, None) for directory in ("usr", "usr/local", "usr/local/bin", "usr/local/share")]
    members += [(file_path.lstrip("/"), files[file_path]) for file_path in sorted(files)]
    with tarfile.open(path, "w:gz", format=tarfile.USTAR_FORMAT) as archive:
        for member, content in members:
            info = tarfile.TarInfo(member)
            if content is None:
                info.type = tarfile.DIRTYPE
                info.mode = 0o755
                archive.addfile(info)
                continue
            info.size = len(content)
            info.mode = 0o644
            archive.addfile(info, io.BytesIO(content))
    return path


def run(root, *arguments):
    """Runs sysinst on a root; the repository is one that is not there."""
    environment = dict(os.environ, PKG_REPO="file:///nonexistent-repository")
    environment.pop("PKG_ROOT", None)
    done = subprocess.run([SYSINST, "-r", root] + list(arguments), capture_output=True, text=True, env=environment, timeout=60)
    return done.returncode, done.stdout + done.stderr


def read(root, path):
    """Returns a file's text, or None when it is not there."""
    try:
        with open(root + path) as stream:
            return stream.read()
    except FileNotFoundError:
        return None


# The packages: the second has a file the first has not, and the other way round.
TOOL = "/usr/local/bin/tool"
OLD = "/usr/local/share/old.txt"
NEW = "/usr/local/share/new.txt"
first = package("tool", "1.0", {TOOL: b"one\n", OLD: b"old\n"})
second = package("tool", "2.0", {TOOL: b"two\n", NEW: b"new\n"})
root = WORK + "/root"
os.makedirs(root, exist_ok=True)

status, text = run(root, "upgrade", first)
check("a package that is not installed is refused", status != 0 and "use install" in text, text)
status, text = run(root, "install", first)
check("install 1.0", status == 0 and read(root, TOOL) == "one\n", text)

# The refusal names a command that does it.
status, text = run(root, "install", second)
check("install of another version is refused", status != 0 and "use upgrade to change its version" in text, text)
status, text = run(root, "upgrade", second)
check("upgrade to the file's version", status == 0 and "1.0" in text and "2.0" in text, text)
check("the files are the new version's", read(root, TOOL) == "two\n" and read(root, NEW) == "new\n" and read(root, OLD) is None)
status, text = run(root, "verify", "tool")
check("verify", status == 0, text)

# The same version changes nothing; -f puts its files back.
with open(root + TOOL, "w") as stream:
    stream.write("changed\n")
status, text = run(root, "upgrade", second)
check("the same version is up to date", status == 0 and "up to date" in text and read(root, TOOL) == "changed\n", text)
status, text = run(root, "upgrade", "-f", second)
check("-f puts the files in place again", status == 0 and read(root, TOOL) == "two\n", text)

# An older version can be put back.
status, text = run(root, "upgrade", first)
check("an older version", status == 0 and read(root, TOOL) == "one\n" and read(root, NEW) is None, text)

if failures:
    print("sysinst-upgrade-file: FAIL")
    sys.exit(1)
print("sysinst-upgrade-file: PASS")
