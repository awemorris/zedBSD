#!/bin/sh
# End-to-end host test of cookie, localStorage, and HTTP cache durability
# across browser restarts using headless weston and the windowed browser:
#   1. Unwritable cookies/local-storage directories recovered before clean exit
#      persist all values to the next run.
#   2. Unreadable (mode 000) cookie and localStorage files are not deleted or
#      overwritten with empty data; when readability returns, localStorage
#      merges existing disk keys with keys written in memory (including a page
#      that calls setItem only once before clean exit, and a read-only refresh
#      after five seconds), and deleting or replacing an unreadable cookie
#      with a session cookie removes its disk record so it does not return.
#   3. Slow disk throttling (RATE=10 and RATE=30, 40 cache responses, 2M char
#      localStorage) keeps the new localStorage value and does not evict
#      already-written HTTP cache responses.
# Last line: browser-storage-keep-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-storage-keep-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)
BROWSER=${BROWSER:-$ROOT/build/browser-linux/bin/browser}
PYTHON=${PYTHON:-/usr/bin/python3}

if [ ! -x "$BROWSER" ]; then
	echo "browser-storage-keep-host-test: FAIL (missing $BROWSER)"
	exit 1
fi
if [ ! -x /usr/bin/weston ]; then
	echo "browser-storage-keep-host-test: FAIL (missing /usr/bin/weston)"
	exit 1
fi

if [ $# -ge 1 ] && [ -n "$1" ]; then
	mkdir -p "$1" || exit 1
	WORK=$(cd "$1" && pwd)
else
	mkdir -p "$ROOT/build/tmp" || exit 1
	WORK=$(mktemp -d "$ROOT/build/tmp/browser-storage-keep.XXXXXX") || exit 1
fi

# Builds the LD_PRELOAD helper that throttles fsync and logs cache unlinks.
cat > "$WORK/slow.c" <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static double
now_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)(ts.tv_sec % 10000) + (double)ts.tv_nsec / 1e9;
}

int
fsync(int fd)
{
	static int (*real_fsync)(int);
	struct stat st;
	char proc_path[64];
	char name[512];
	const char *tail;
	ssize_t n;
	double begin;
	int rate;

	if (real_fsync == NULL)
		real_fsync = (int (*)(int))dlsym(RTLD_NEXT, "fsync");
	rate = getenv("RATE") != NULL ? atoi(getenv("RATE")) : 10;
	if (rate <= 0)
		rate = 10;
	begin = now_sec();
	snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", fd);
	n = readlink(proc_path, name, sizeof(name) - 1);
	name[n > 0 ? n : 0] = '\0';
	if (fstat(fd, &st) == 0)
		usleep((useconds_t)((unsigned long)st.st_size / (unsigned long)rate + 5000UL));
	tail = strstr(name, "browser/");
	fprintf(stderr, "SYNC %.2f-%.2f %ld %.80s\n", begin, now_sec(), (long)st.st_size, tail != NULL ? tail + 8 : name);
	return real_fsync(fd);
}

int
unlink(const char *path)
{
	static int (*real_unlink)(const char *);
	const char *tail;

	if (real_unlink == NULL)
		real_unlink = (int (*)(const char *))dlsym(RTLD_NEXT, "unlink");
	tail = strstr(path, "browser/");
	fprintf(stderr, "UNLINK %.2f %.80s\n", now_sec(), tail != NULL ? tail + 8 : path);
	return real_unlink(path);
}
EOF

${CC:-gcc} -shared -fPIC -O2 -Wall -Wextra -Werror "$WORK/slow.c" -o "$WORK/slow.so" -ldl > "$WORK/slow.build.log" 2>&1
if [ $? -ne 0 ] || [ -s "$WORK/slow.build.log" ]; then
	cat "$WORK/slow.build.log"
	echo "browser-storage-keep-host-test: FAIL (build slow.so)"
	exit 1
fi

export TMPDIR="$WORK"
"$PYTHON" -I - "$WORK" "$BROWSER" "$WORK/slow.so" <<'PY'
import http.server
import os
import socketserver
import subprocess
import sys
import threading
import time
import urllib.parse

WORK = sys.argv[1]
BROWSER = sys.argv[2]
SLOW_SO = sys.argv[3]
BIG_8M = b"/*" + b"x" * (8 << 20) + b"*/"
BIG_1M = BIG_8M[:1000000]

failures = 0
run_count = 0


def start_server(routes, told_list, told_event=None):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            parsed = urllib.parse.urlsplit(self.path)
            path = parsed.path
            body = b""
            ctype = "text/plain"
            cc = "no-store"
            if path in routes:
                body, ctype, cc = routes[path]
            elif path.startswith("/big"):
                body, ctype, cc = BIG_8M, "text/javascript", "max-age=99999"
            elif path.startswith("/mid"):
                body, ctype, cc = BIG_1M, "text/javascript", "max-age=99999"
            elif path == "/told":
                msg = urllib.parse.unquote(parsed.query)
                told_list.append(msg)
                if told_event is not None:
                    told_event.set()
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Cache-Control", cc)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = Server(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def run_browser(home_dir, run_name, url, settle_ms, extra_env=None, on_running=None, timeout_s=90):
    global run_count

    # The compositor's socket path must fit a unix socket address (108
    # bytes), so its directory and name are numbers, not the run's name.
    run_count += 1
    rt_dir = os.path.join(WORK, f"r{run_count}")
    tmp_dir = os.path.join(WORK, "tmp-" + run_name)
    os.makedirs(rt_dir, exist_ok=True)
    os.makedirs(tmp_dir, exist_ok=True)
    os.makedirs(os.path.join(home_dir, "data"), exist_ok=True)
    os.chmod(rt_dir, 0o700)

    ap_path = os.path.join(WORK, "ap-" + run_name + ".txt")
    with open(ap_path, "w") as f:
        f.write(f"wait-load 30000\nsettle {settle_ms}\nquit\n")

    display = f"w{os.getpid()}"
    env = dict(os.environ)
    env.update({
        "XDG_RUNTIME_DIR": rt_dir,
        "WAYLAND_DISPLAY": display,
        "HOME": home_dir,
        "XDG_DATA_HOME": os.path.join(home_dir, "data"),
        "TMPDIR": tmp_dir,
        "BROWSER_AUTOPILOT": ap_path,
    })

    wlog_path = os.path.join(WORK, "weston-" + run_name + ".log")
    blog_path = os.path.join(WORK, "browser-" + run_name + ".log")
    wlog = open(wlog_path, "w")
    blog = open(blog_path, "w")
    weston = subprocess.Popen(
        [
            "/usr/bin/weston",
            "--no-config",
            "--backend=headless",
            "--renderer=pixman",
            "--shell=kiosk-shell.so",
            "--width=1024",
            "--height=768",
            "--socket=" + display,
            "--idle-time=0",
        ],
        env=env,
        stdout=wlog,
        stderr=wlog,
    )
    sock = os.path.join(rt_dir, display)
    for _ in range(80):
        if os.path.exists(sock):
            break
        time.sleep(0.05)

    benv = dict(env)
    if extra_env:
        benv.update(extra_env)
    browser = subprocess.Popen(
        [BROWSER, "--no-gpu", url],
        env=benv,
        stdout=blog,
        stderr=blog,
    )
    rc = -1
    try:
        if on_running is not None:
            on_running()
        rc = browser.wait(timeout=timeout_s)
    finally:
        for p in (browser, weston):
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    p.kill()
        blog.close()
        wlog.close()

    with open(blog_path, "r", errors="replace") as f:
        log_text = f.read()
    return rc, log_text


def check(cond, name, detail):
    global failures
    if cond:
        print(f"PASS {name}: {detail}")
    else:
        print(f"FAIL {name}: {detail}")
        failures += 1


# Test 1: Unwritable cookies/local-storage directories recovered before exit.
def test_unwritable_dir():
    home = os.path.join(WORK, "home-unwritable")
    store_root = os.path.join(home, "data", "keiland", "browser")
    for sub in ("cookies", "local-storage"):
        d = os.path.join(store_root, sub)
        os.makedirs(d, exist_ok=True)
        os.chmod(d, 0o500)

    told = []
    ev = threading.Event()
    set_page = (
        b"<!doctype html><script>"
        b"document.cookie='persist=yes; max-age=3600';"
        b"localStorage.setItem('theme','dark');"
        b"fetch('/told?set-done');"
        b"</script>"
    )
    check_page = (
        b"<!doctype html><script>"
        b"fetch('/told?'+encodeURIComponent('c='+document.cookie+'|l='+localStorage.getItem('theme')));"
        b"</script>"
    )
    srv = start_server({"/set": (set_page, "text/html", "no-store"),
                        "/check": (check_page, "text/html", "no-store")}, told, ev)
    port = srv.server_port
    try:
        def restore_dirs():
            ev.wait(timeout=20)
            time.sleep(1.0)
            for sub in ("cookies", "local-storage"):
                os.chmod(os.path.join(store_root, sub), 0o700)

        rc1, _ = run_browser(home, "unwritable-1", f"http://127.0.0.1:{port}/set", 2500, on_running=restore_dirs)
        told.clear()
        ev.clear()
        rc2, _ = run_browser(home, "unwritable-2", f"http://127.0.0.1:{port}/check", 1500)
        ans = told[-1] if told else ""
        ok = (rc1 == 0 and rc2 == 0 and "persist=yes" in ans and "l=dark" in ans)
        check(ok, "unwritable_dir", f"rc1={rc1} rc2={rc2} readback={ans!r}")
    finally:
        for sub in ("cookies", "local-storage"):
            d = os.path.join(store_root, sub)
            if os.path.isdir(d):
                os.chmod(d, 0o700)
        srv.shutdown()
        srv.server_close()


# Test 2: Mode 000 existing files preserved, and localStorage merges once readable again.
def test_mode000_preserved():
    if os.geteuid() == 0:
        print("SKIP mode000_preserved: running as root")
        return

    home = os.path.join(WORK, "home-mode000")
    store_root = os.path.join(home, "data", "keiland", "browser")
    told = []
    ev = threading.Event()
    init_page = (
        b"<!doctype html><script>"
        b"document.cookie='keep=orig; max-age=3600';"
        b"localStorage.setItem('oldk','oldv');"
        b"fetch('/told?init');"
        b"</script>"
    )
    touch_page = (
        b"<!doctype html><script>"
        b"var c=document.cookie;"
        b"var o=localStorage.getItem('oldk');"
        b"localStorage.setItem('tempk','tempv');"
        b"fetch('/told?touch:' + c + '|' + o + '|' + localStorage.getItem('tempk'));"
        b"</script>"
    )
    merge_page = (
        b"<!doctype html><script>"
        b"localStorage.setItem('newk1','newv1');"
        b"fetch('/told?step1').then(function(){"
        b"  setTimeout(function(){"
        b"    localStorage.setItem('newk2','newv2');"
        b"    fetch('/told?step2:' + localStorage.getItem('oldk') + '|' + localStorage.getItem('newk1'));"
        b"  }, 5600);"
        b"});"
        b"</script>"
    )
    check_page = (
        b"<!doctype html><script>"
        b"fetch('/told?'+encodeURIComponent('c='+document.cookie+'|old='+localStorage.getItem('oldk')+'|n1='+localStorage.getItem('newk1')+'|n2='+localStorage.getItem('newk2')));"
        b"</script>"
    )
    srv = start_server({
        "/init": (init_page, "text/html", "no-store"),
        "/touch": (touch_page, "text/html", "no-store"),
        "/merge": (merge_page, "text/html", "no-store"),
        "/check": (check_page, "text/html", "no-store"),
    }, told, ev)
    port = srv.server_port
    cookie_files = []
    ls_files = []
    try:
        rc1, _ = run_browser(home, "m000-init", f"http://127.0.0.1:{port}/init", 1500)
        cdir = os.path.join(store_root, "cookies")
        ldir = os.path.join(store_root, "local-storage")
        cookie_files = [os.path.join(cdir, x) for x in os.listdir(cdir)] if os.path.isdir(cdir) else []
        ls_files = [os.path.join(ldir, x) for x in os.listdir(ldir)] if os.path.isdir(ldir) else []
        check(rc1 == 0 and len(cookie_files) == 1 and len(ls_files) == 1,
              "mode000_setup", f"rc1={rc1} cookies={len(cookie_files)} ls={len(ls_files)}")
        if not (cookie_files and ls_files):
            return

        # Make both files mode 000, run browser (reads & writes a new key), exit without restoring mode.
        for f in cookie_files + ls_files:
            os.chmod(f, 0o000)
        told.clear()
        rc2, log2 = run_browser(home, "m000-touch", f"http://127.0.0.1:{port}/touch", 1500)
        still_exist = all(os.path.exists(f) for f in cookie_files + ls_files)
        for f in cookie_files + ls_files:
            if os.path.exists(f):
                os.chmod(f, 0o600)

        told.clear()
        rc3, _ = run_browser(home, "m000-check1", f"http://127.0.0.1:{port}/check", 1500)
        ans1 = told[-1] if told else ""
        ok_keep = (rc2 == 0 and rc3 == 0 and still_exist and "keep=orig" in ans1 and "old=oldv" in ans1 and "could not save" in log2)
        check(ok_keep, "mode000_preserved", f"exist={still_exist} readback={ans1!r} warned={'could not save' in log2}")

        # Now make localStorage mode 000, write newk1, restore mode while running, wait >5s, write newk2 -> both old and new survive.
        if not all(os.path.exists(f) for f in ls_files):
            check(False, "mode000_local_merge", "localStorage file was deleted before merge subtest")
            return
        for f in ls_files:
            os.chmod(f, 0o000)
        told.clear()
        ev.clear()

        def restore_after_step1():
            ev.wait(timeout=20)
            for f in ls_files:
                if os.path.exists(f):
                    os.chmod(f, 0o600)

        rc4, log4 = run_browser(home, "m000-merge", f"http://127.0.0.1:{port}/merge", 7500, on_running=restore_after_step1)
        told.clear()
        rc5, _ = run_browser(home, "m000-check2", f"http://127.0.0.1:{port}/check", 1500)
        ans2 = told[-1] if told else ""
        ok_merge = (rc4 == 0 and rc5 == 0 and "old=oldv" in ans2 and "n1=newv1" in ans2 and "n2=newv2" in ans2)
        check(ok_merge, "mode000_local_merge", f"rc4={rc4} rc5={rc5} readback={ans2!r}")
    finally:
        for f in cookie_files + ls_files:
            if os.path.exists(f):
                os.chmod(f, 0o600)
        srv.shutdown()
        srv.server_close()


# Test 2b: Single setItem while localStorage is mode 000 persists on clean exit after recovery,
# and storage_area_of refreshes an unread area on getItem after 5 seconds.
def test_mode000_local_single_set():
    if os.geteuid() == 0:
        print("SKIP mode000_local_single_set: running as root")
        return

    home = os.path.join(WORK, "home-m000-single")
    store_root = os.path.join(home, "data", "keiland", "browser")
    told = []
    ev = threading.Event()
    init_page = (
        b"<!doctype html><script>"
        b"localStorage.setItem('oldk','oldv');"
        b"fetch('/told?init');"
        b"</script>"
    )
    single_page = (
        b"<!doctype html><script>"
        b"localStorage.setItem('only1','val1');"
        b"fetch('/told?single');"
        b"</script>"
    )
    refresh_page = (
        b"<!doctype html><script>"
        b"localStorage.setItem('rkey','rval');"
        b"fetch('/told?rset').then(function(){"
        b"  setTimeout(function(){"
        b"    fetch('/told?rgot:' + localStorage.getItem('oldk') + '|' + localStorage.getItem('rkey'));"
        b"  }, 5600);"
        b"});"
        b"</script>"
    )
    check_page = (
        b"<!doctype html><script>"
        b"fetch('/told?'+encodeURIComponent('old='+localStorage.getItem('oldk')+'|only1='+localStorage.getItem('only1')+'|rkey='+localStorage.getItem('rkey')));"
        b"</script>"
    )
    srv = start_server({
        "/init": (init_page, "text/html", "no-store"),
        "/single": (single_page, "text/html", "no-store"),
        "/refresh": (refresh_page, "text/html", "no-store"),
        "/check": (check_page, "text/html", "no-store"),
    }, told, ev)
    port = srv.server_port
    ls_files = []
    try:
        rc1, _ = run_browser(home, "m000-s-init", f"http://127.0.0.1:{port}/init", 1500)
        ldir = os.path.join(store_root, "local-storage")
        ls_files = [os.path.join(ldir, x) for x in os.listdir(ldir)] if os.path.isdir(ldir) else []
        if not (rc1 == 0 and len(ls_files) == 1):
            check(False, "mode000_local_single_set", f"setup failed rc1={rc1} files={len(ls_files)}")
            return

        # Single setItem while unreadable, disk recovers before 5s throttle, then clean exit.
        for f in ls_files:
            os.chmod(f, 0o000)
        told.clear()
        ev.clear()

        def restore_single():
            ev.wait(timeout=20)
            time.sleep(0.5)
            for f in ls_files:
                if os.path.exists(f):
                    os.chmod(f, 0o600)

        rc2, _ = run_browser(home, "m000-s-set", f"http://127.0.0.1:{port}/single", 1500, on_running=restore_single)
        told.clear()
        rc3, _ = run_browser(home, "m000-s-check", f"http://127.0.0.1:{port}/check", 1500)
        ans = told[-1] if told else ""
        ok_single = (rc2 == 0 and rc3 == 0 and "old=oldv" in ans and "only1=val1" in ans)
        check(ok_single, "mode000_local_single_set", f"rc2={rc2} rc3={rc3} readback={ans!r}")

        # Refresh on getItem after 5s once readable again (without a second setItem).
        for f in ls_files:
            os.chmod(f, 0o000)
        told.clear()
        ev.clear()

        def restore_refresh():
            ev.wait(timeout=20)
            for f in ls_files:
                if os.path.exists(f):
                    os.chmod(f, 0o600)

        rc4, _ = run_browser(home, "m000-s-refresh", f"http://127.0.0.1:{port}/refresh", 7000, on_running=restore_refresh)
        seen = told[-1] if told else ""
        told.clear()
        rc5, _ = run_browser(home, "m000-s-check2", f"http://127.0.0.1:{port}/check", 1500)
        ans2 = told[-1] if told else ""
        ok_refresh = (rc4 == 0 and rc5 == 0 and seen == "rgot:oldv|rval" and "old=oldv" in ans2 and "rkey=rval" in ans2)
        check(ok_refresh, "mode000_local_get_refresh", f"rc4={rc4} rc5={rc5} seen={seen!r} readback={ans2!r}")
    finally:
        for f in ls_files:
            if os.path.exists(f):
                os.chmod(f, 0o600)
        srv.shutdown()
        srv.server_close()


# Test 2c: Deleting or replacing an unreadable startup cookie with a session cookie
# removes its disk record so the old persistent value does not return on next startup.
def test_mode000_cookie_remove_and_session():
    if os.geteuid() == 0:
        print("SKIP mode000_cookie_remove_and_session: running as root")
        return

    for case_name, mut_path, mut_script, expect_live in (
        ("mode000_cookie_delete", "/del",
         b"<!doctype html><script>document.cookie='keep=; max-age=0';fetch('/told?done');</script>",
         None),
        ("mode000_cookie_session", "/sess",
         b"<!doctype html><script>document.cookie='keep=temp';fetch('/told?'+encodeURIComponent('live='+document.cookie));</script>",
         "keep=temp"),
    ):
        home = os.path.join(WORK, "home-" + case_name)
        store_root = os.path.join(home, "data", "keiland", "browser")
        told = []
        ev = threading.Event()
        init_page = (
            b"<!doctype html><script>"
            b"document.cookie='keep=orig; max-age=3600';"
            b"fetch('/told?init');"
            b"</script>"
        )
        check_page = (
            b"<!doctype html><script>"
            b"fetch('/told?'+encodeURIComponent('c='+document.cookie));"
            b"</script>"
        )
        srv = start_server({
            "/init": (init_page, "text/html", "no-store"),
            mut_path: (mut_script, "text/html", "no-store"),
            "/check": (check_page, "text/html", "no-store"),
        }, told, ev)
        port = srv.server_port
        cfiles = []
        try:
            rc1, _ = run_browser(home, case_name + "-init", f"http://127.0.0.1:{port}/init", 1500)
            cdir = os.path.join(store_root, "cookies")
            cfiles = [os.path.join(cdir, x) for x in os.listdir(cdir)] if os.path.isdir(cdir) else []
            if not (rc1 == 0 and len(cfiles) == 1):
                check(False, case_name, f"setup failed rc1={rc1} files={len(cfiles)}")
                continue

            for f in cfiles:
                os.chmod(f, 0o000)
            told.clear()
            ev.clear()

            def restore_cfiles():
                ev.wait(timeout=20)
                time.sleep(0.5)
                for f in cfiles:
                    if os.path.exists(f):
                        os.chmod(f, 0o600)

            rc2, _ = run_browser(home, case_name + "-mut", f"http://127.0.0.1:{port}{mut_path}", 1500, on_running=restore_cfiles)
            live = told[-1] if told else ""
            told.clear()
            rc3, _ = run_browser(home, case_name + "-check", f"http://127.0.0.1:{port}/check", 1500)
            ans = told[-1] if told else ""
            ok = (rc2 == 0 and rc3 == 0 and "keep=" not in ans)
            if expect_live is not None:
                ok = ok and (expect_live in live)
            check(ok, case_name, f"rc2={rc2} rc3={rc3} live={live!r} readback={ans!r}")
        finally:
            for f in cfiles:
                if os.path.exists(f):
                    os.chmod(f, 0o600)
            srv.shutdown()
            srv.server_close()


# Test 3: Slow disk (RATE=10 and RATE=30) with LS=2000000 NN=40 keeps new value and preserves cache files.
def preload_with_asan(slow_so):
    try:
        out = subprocess.check_output(["ldd", BROWSER], text=True, stderr=subprocess.DEVNULL)
    except Exception:
        return slow_so
    for line in out.splitlines():
        if "libasan.so" in line and "=>" in line:
            parts = line.split("=>", 1)[1].strip().split()
            if parts and os.path.exists(parts[0]):
                return parts[0] + ":" + slow_so
    return slow_so


def test_slow_disk(rate):
    home = os.path.join(WORK, f"home-slow-{rate}")
    store_root = os.path.join(home, "data", "keiland", "browser")
    told = []
    ls_len = 2000000
    nn = 40
    page = (
        f"<!doctype html><title>t</title><p>x</p><script>"
        f"const say=t=>fetch('/told?'+encodeURIComponent(t));"
        f"(async()=>{{"
        f"  document.cookie='first=1; max-age=99999';"
        f"  localStorage.setItem('k','before'+'b'.repeat({ls_len}));"
        f"  await say('first');"
        f"  await Promise.all(Array.from({{length:{nn}}},(_,i)=>fetch((i%2?'/big':'/mid')+i+'.js').then(r=>r.arrayBuffer())));"
        f"  await say('fetched');"
        f"  document.cookie='second=2; max-age=99999';"
        f"  localStorage.setItem('k','after'+'a'.repeat({ls_len}));"
        f"  await say('second');"
        f"}})()"
        f"</script>"
    ).encode()
    check_page = (
        b"<!doctype html><script>"
        b"var v=localStorage.getItem('k')||'';"
        b"fetch('/told?'+encodeURIComponent('c='+document.cookie+'|head='+v.slice(0,8)+'|len='+v.length));"
        b"</script>"
    )
    srv = start_server({"/": (page, "text/html", "no-store"),
                        "/check": (check_page, "text/html", "no-store")}, told)
    port = srv.server_port
    try:
        extra = {"LD_PRELOAD": preload_with_asan(SLOW_SO), "RATE": str(rate)}
        rc1, log1 = run_browser(home, f"slow-{rate}-1", f"http://127.0.0.1:{port}/", 9000, extra_env=extra, timeout_s=120)
        cache_unlinks = [line for line in log1.splitlines() if line.startswith("UNLINK ") and "cache/" in line]
        cache_dir = os.path.join(store_root, "cache")
        cache_count = len(os.listdir(cache_dir)) if os.path.isdir(cache_dir) else 0

        told.clear()
        rc2, _ = run_browser(home, f"slow-{rate}-2", f"http://127.0.0.1:{port}/check", 1500)
        ans = told[-1] if told else ""
        expected_len = 5 + ls_len
        ok = (
            rc1 == 0
            and rc2 == 0
            and "first=1" in ans
            and "second=2" in ans
            and "head=afteraaa" in ans
            and f"len={expected_len}" in ans
            and len(cache_unlinks) == 0
            and cache_count > 1
        )
        check(
            ok,
            f"slow_disk_rate_{rate}",
            f"rc1={rc1} rc2={rc2} cache_files={cache_count} cache_unlinks={len(cache_unlinks)} readback={ans!r}",
        )
    finally:
        srv.shutdown()
        srv.server_close()


test_unwritable_dir()
test_mode000_preserved()
test_mode000_local_single_set()
test_mode000_cookie_remove_and_session()
test_slow_disk(10)
test_slow_disk(30)

if failures:
    print(f"browser-storage-keep-host-test: FAIL ({failures} failures)")
    sys.exit(1)
print("browser-storage-keep-host-test: PASS")
PY
