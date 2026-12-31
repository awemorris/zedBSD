# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Upgrades scratch systems with a sysinst built for the host and checks which
# loader is in the ESP afterwards, what was fetched, and what was told.  Run by
# tests/sysinst-loader-follow-host-test.sh with the directory it built in.
#
# The rule that is checked: the loader in the ESP is the one of the release the
# kernel in place is of.  When the kernel is not upgraded, the kernel's tarball
# is fetched for its loader once for each release, and not at all when no
# loader could be put in place anyway.

import gzip
import hashlib
import io
import json
import os
import subprocess
import sys
import tarfile

BASE = sys.argv[1]
SERVER = BASE + "/server"
KERNEL = "zedbsd-kernel-x86_64.tar"
ROOTFS = "zedbsd-rootfs-x86_64.tar"

# The releases: tag to the time of publication.
RELEASES = {"r1": "2026-11-01T00:00:00Z", "r2": "2026-12-01T00:00:00Z", "r3": "2026-12-20T00:00:00Z"}

# The text that only zedBSD's loader holds.
MARK = "\\ZEDBSD.CFG".encode("utf-16-le")

failures = 0
number = 0


def check(what, condition, detail=""):
    global failures
    if not condition:
        failures += 1
        print("FAIL %s%s" % (what, ": " + detail.replace("\n", " | ") if detail else ""))


def loader(tag):
    return b"MZ loader " + tag.encode() + b" " + MARK + b" end"


def kernel(tag):
    return b"kernel " + tag.encode() + b"\0zedBSD 1.0.0 (" + tag.encode() + b")\0"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as handle:
        handle.write(data)


def read(path):
    if not os.path.isfile(path):
        return None
    with open(path, "rb") as handle:
        return handle.read()


def tarball(members):
    """A ustar archive of (name, bytes) members; bytes None is a directory."""
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w", format=tarfile.USTAR_FORMAT) as archive:
        for name, content in members:
            info = tarfile.TarInfo(name)
            info.mode = 0o755 if content is None else 0o644
            if content is None:
                info.type = tarfile.DIRTYPE
                archive.addfile(info)
            else:
                info.size = len(content)
                archive.addfile(info, io.BytesIO(content))
    return buffer.getvalue()


def kernel_tarball(tag, with_loader):
    lines = "format\t1\nboot\tvmunix\t/boot/vmunix\t%d\t%s\n" % (len(kernel(tag)), digest(kernel(tag)))
    members = [("boot/vmunix", kernel(tag))]
    if with_loader:
        lines += "boot\tBOOTX64.EFI\tesp:/EFI/BOOT/BOOTX64.EFI\t%d\t%s\n" % (len(loader(tag)), digest(loader(tag)))
        members.append(("boot/BOOTX64.EFI", loader(tag)))
    return tarball([("index", lines.encode())] + members)


def rootfs_tarball(tag):
    # Long enough that the padding of the archive stays within what a unit of its size may hold.
    text = ("hello " + tag + "\n").encode() * 780
    unit = gzip.compress(tarball([("usr", None), ("usr/bin", None), ("usr/bin/hello", text)]), mtime=0)
    line = "format\t1\nunit\tbase\tBase\tbase\t%s\t%d\t%d\t3\t%s\t-\n" % (tag, len(unit), len(text), digest(unit))
    return tarball([("index", line.encode()), ("units/base.tar.gz", unit)])


def serve(tags, with_loader=True):
    """Publishes the releases, the newest first, and forgets the requests."""
    items = []
    for tag in tags:
        assets = []
        for name, data in ((KERNEL, kernel_tarball(tag, with_loader)), (ROOTFS, rootfs_tarball(tag))):
            write("%s/%s/%s" % (SERVER, tag, name), data)
            assets.append({"name": name, "size": len(data), "digest": "sha256:" + digest(data),
                           "browser_download_url": "https://test.invalid/%s/%s" % (tag, name)})
        items.append({"tag_name": tag, "draft": False, "prerelease": False, "published_at": RELEASES[tag], "assets": assets})
    write(SERVER + "/releases.json", json.dumps(items).encode())
    write(SERVER + "/requests", b"")


def fetched():
    """The assets fetched since the last call."""
    names = [name for name in read(SERVER + "/requests").decode().split("\n") if name and name != "releases.json"]
    write(SERVER + "/requests", b"")
    return names


def system(name, kernel_tag, rootfs_tag, esp):
    """A scratch system of a release, with the files of esp ({path: bytes}, or None for no ESP)."""
    global number
    number += 1
    root = "%s/system-%d-%s" % (BASE, number, name)
    write(root + "/boot/vmunix", kernel(kernel_tag))
    write(root + "/usr/share/zedbsd/moved-paths", b"")
    for record, tag in (("version", rootfs_tag), ("kernel", kernel_tag)):
        write(root + "/var/db/sysinst/" + record, ("tag=%s\npublished=%s\nmtime=0\nprerelease=0\narch=x86_64\nkernel_sha256=%s\n"
              % (tag, RELEASES[tag], digest(kernel(kernel_tag)))).encode())
    if esp is not None:
        os.makedirs(root + "/boot/efi")
        for path, data in esp.items():
            write(root + "/boot/efi/" + path, data)
    return root


def upgrade(root, *words):
    """Runs an upgrade with the output for programs; gives the status and the lines."""
    environment = {"PATH": "/usr/sbin:/usr/bin:/sbin:/bin", "TMPDIR": BASE, "SYSINST_ROOT": root,
                   "PKG_REPO": "file:///nonexistent-repository"}
    done = subprocess.run(["unshare", "-Ur", BASE + "/sysinst", "-m", "upgrade"] + list(words), env=environment,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
    return done.returncode, done.stdout


def esp(root, path):
    return read(root + "/boot/efi/" + path)


def names(root, path):
    return sorted(os.listdir(root + "/boot/efi/" + path))


def test_kernel_current():
    """The kernel is the release's and the loader is older: the loader is replaced, once."""
    what = "kernel current"
    serve(["r2", "r1"])
    root = system("current", "r2", "r2", {"EFI/ZEDBSD/BOOTX64.EFI": loader("r1")})
    status, out = upgrade(root, "kernel")
    check(what, status == 0, "status %d: %s" % (status, out))
    check(what + ": the loader", esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r2"), out)
    check(what + ": the one before is kept", esp(root, "EFI/ZEDBSD/BOOTX64.OLD") == loader("r1"))
    check(what + ": what is told", "NOTE loader-updated: EFI/ZEDBSD/BOOTX64.EFI" in out.split("\n"), out)
    check(what + ": a restart is asked for", "DONE reboot-required" in out.split("\n"), out)
    check(what + ": one tarball", fetched() == ["r2/" + KERNEL])

    # A second upgrade has nothing to do and fetches nothing.
    status, out = upgrade(root, "kernel")
    check(what + ", again", status == 0 and "DONE up-to-date" in out.split("\n"), "status %d: %s" % (status, out))
    check(what + ", again: no tarball", fetched() == [])

    # A loader that the user put back by hand is left alone until the kernel changes.
    write(root + "/boot/efi/EFI/ZEDBSD/BOOTX64.EFI", loader("r1"))
    status, out = upgrade(root, "kernel")
    check(what + ", put back by hand", status == 0 and esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r1"), out)
    check(what + ", put back by hand: no tarball", fetched() == [])


def test_after_root_file_system():
    """An older sysinst upgraded the kernel only; the one that comes with the root file system replaces the loader."""
    what = "after the root file system"
    serve(["r2", "r1"])
    root = system("after", "r2", "r1", {"EFI/zedbsd/BOOTX64.EFI": loader("r1"), "EFI/BOOT/BOOTX64.EFI": b"MZ another"})
    status, out = upgrade(root, "rootfs")
    check(what, status == 0, "status %d: %s" % (status, out))
    check(what + ": the loader", esp(root, "EFI/zedbsd/BOOTX64.EFI") == loader("r2"), out)
    check(what + ": no second directory", names(root, "EFI") == ["BOOT", "zedbsd"], str(names(root, "EFI")))
    check(what + ": another system's stays", esp(root, "EFI/BOOT/BOOTX64.EFI") == b"MZ another")
    check(what + ": what was fetched", fetched() == ["r2/" + ROOTFS, "r2/" + KERNEL])


def test_with_kernel():
    """The kernel is upgraded: its loader comes from the same tarball."""
    what = "with the kernel"
    serve(["r2", "r1"])
    root = system("with", "r1", "r1", {"EFI/zedbsd/BOOTX64.EFI": loader("r1")})
    status, out = upgrade(root, "kernel")
    check(what, status == 0, "status %d: %s" % (status, out))
    check(what + ": the loader", esp(root, "EFI/zedbsd/BOOTX64.EFI") == loader("r2"), out)
    check(what + ": one tarball", fetched() == ["r2/" + KERNEL])
    status, out = upgrade(root, "kernel")
    check(what + ", again: no tarball", status == 0 and fetched() == [], out)


def test_same_loader():
    """The loader is the release's already: it is not written, and the tarball is fetched once."""
    what = "the same loader"
    serve(["r2", "r1"])
    root = system("same", "r2", "r2", {"EFI/BOOT/BOOTX64.EFI": loader("r2")})
    status, out = upgrade(root, "kernel")
    check(what, status == 0 and "DONE up-to-date" in out.split("\n"), "status %d: %s" % (status, out))
    check(what + ": nothing is written", names(root, "EFI/BOOT") == ["BOOTX64.EFI"], str(names(root, "EFI/BOOT")))
    check(what + ": one tarball", fetched() == ["r2/" + KERNEL])
    status, out = upgrade(root, "kernel")
    check(what + ", again: no tarball", status == 0 and fetched() == [], out)


def test_nothing_to_replace():
    """No loader could be put in place: nothing is fetched, and the reason and what to do are told."""
    cases = (("no loader", {"readme": b"x"}, "no loader in the ESP"),
             ("another's", {"EFI/Boot/bootx64.efi": b"MZ another"}, "the loader in the ESP is not zedBSD's"))
    for what, files, reason in cases:
        serve(["r2", "r1"])
        root = system("nothing", "r2", "r2", files)
        status, out = upgrade(root, "kernel")
        check(what, status == 0 and "DONE up-to-date" in out.split("\n"), "status %d: %s" % (status, out))
        check(what + ": the reason", "NOTE loader-not-updated: " + reason in out.split("\n"), out)
        check(what + ": what to do", "NOTE loader-advice: " in out, out)
        check(what + ": no tarball", fetched() == [])
        for path, data in files.items():
            check(what + ": the ESP is as it was", esp(root, path) == data)

    # A system with no ESP, as one that BIOS started, is told nothing.
    serve(["r2", "r1"])
    root = system("bios", "r2", "r2", None)
    status, out = upgrade(root, "kernel")
    check("no ESP", status == 0 and "loader" not in out and fetched() == [], "status %d: %s" % (status, out))


def test_unknown_kernel():
    """A kernel of no known release is upgraded, and one that is kept has no loader to follow."""
    what = "an unknown kernel"
    serve(["r2", "r1"])
    root = system("unknown", "r2", "r1", {"EFI/ZEDBSD/BOOTX64.EFI": loader("r1")})
    write(root + "/boot/vmunix", b"built by hand")
    status, out = upgrade(root, "rootfs")
    check(what, status == 0 and esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r1"), "status %d: %s" % (status, out))
    check(what + ": only the root file system", fetched() == ["r2/" + ROOTFS])


def test_never_older():
    """After the way back to the previous kernel, the newer loader stays."""
    what = "the previous kernel"
    serve(["r3", "r2"])
    root = system("previous", "r2", "r2", {"EFI/ZEDBSD/BOOTX64.EFI": loader("r2")})
    status, out = upgrade(root, "kernel")
    check(what + ": the upgrade", status == 0 and esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r3"), out)
    environment = {"PATH": "/usr/bin:/bin", "SYSINST_ROOT": root}
    subprocess.run(["unshare", "-Ur", BASE + "/sysinst", "kernel", "previous"], env=environment, check=False,
                   stdout=subprocess.DEVNULL, timeout=60)
    check(what + ": it is back", read(root + "/boot/vmunix") == kernel("r2"))
    fetched()
    status, out = upgrade(root, "rootfs")
    check(what, status == 0 and esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r3"), "status %d: %s" % (status, out))
    check(what + ": only the root file system", fetched() == ["r3/" + ROOTFS])


def test_release_without_loader():
    """The kernel's release has no loader: told once, with nothing failed."""
    what = "a release without a loader"
    serve(["r2", "r1"], with_loader=False)
    root = system("without", "r2", "r2", {"EFI/ZEDBSD/BOOTX64.EFI": loader("r1")})
    status, out = upgrade(root, "kernel")
    check(what, status == 0 and esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r1"), "status %d: %s" % (status, out))
    fetched()
    status, out = upgrade(root, "kernel")
    check(what + ", again: no tarball", status == 0 and fetched() == [], out)


def test_failed_fetch():
    """The tarball cannot be fetched: a warning and a failed upgrade, and the next one does it."""
    what = "a failed fetch"
    serve(["r2", "r1"])
    root = system("failed", "r2", "r2", {"EFI/ZEDBSD/BOOTX64.EFI": loader("r1")})
    write(SERVER + "/fail-assets", b"")
    status, out = upgrade(root, "kernel")
    os.rename(SERVER + "/fail-assets", SERVER + "/fail-assets.done")
    check(what, status == 1 and "WARN the loader was not updated" in out.split("\n"), "status %d: %s" % (status, out))
    check(what + ": the loader stays", esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r1"))
    fetched()
    status, out = upgrade(root, "kernel")
    check(what + ", the next one", status == 0 and esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r2"), out)


def test_plan():
    """-n tells the loader that would be fetched, and fetches nothing."""
    what = "the plan"
    serve(["r2", "r1"])
    root = system("plan", "r2", "r2", {"EFI/ZEDBSD/BOOTX64.EFI": loader("r1")})
    status, out = upgrade(root, "-n", "kernel")
    check(what, status == 0 and "PLAN loader r2 " + KERNEL in out.split("\n"), "status %d: %s" % (status, out))
    check(what + ": nothing is done", fetched() == [] and esp(root, "EFI/ZEDBSD/BOOTX64.EFI") == loader("r1"))


test_kernel_current()
test_after_root_file_system()
test_with_kernel()
test_same_loader()
test_nothing_to_replace()
test_unknown_kernel()
test_never_older()
test_release_without_loader()
test_failed_fetch()
test_plan()
print("sysinst-loader-follow-host-test: " + ("FAIL (%d)" % failures if failures else "PASS"))
sys.exit(1 if failures else 0)
