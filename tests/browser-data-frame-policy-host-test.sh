#!/bin/sh
# Checks the Content-Security-Policy of the data: document of an iframe, and of
# the about:blank one a script navigates it to (page/frame-load.c), on the Linux
# host: each is under the policies of the document that started its load, 'self'
# staying the origin of that one.  Each frame has a picture of the page's origin
# and one of another, and the requests the server saw are compared with those
# Chromium 156 makes.  A data: document gone back to in the history is under
# the policies it was first under.  Checks too that document.open() cancels the
# navigation its frame waits to start.
# Last line: browser-data-frame-policy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-data-frame-policy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-data-frame-policy}
[ -x "$browser" ] || { echo "browser-data-frame-policy-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
server=
failed=0

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The server: the pages on its first port, the other origin on its second, a line in the log for each picture asked for.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" "$work/requests" 2> "$work/server.log" <<'PY' &
import base64
import http.server
import sys
import threading
import urllib.parse

PORT_FILE, LOG_FILE = sys.argv[1], sys.argv[2]
PICTURE = base64.b64decode("R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7")
SELF = {"Content-Security-Policy": "img-src 'self'"}
NONE = {"Content-Security-Policy": "img-src 'none'"}
REPORT = {"Content-Security-Policy-Report-Only": "img-src 'none'"}
SCRIPT = {"Content-Security-Policy": "script-src 'nonce-n'"}


def data(tag, before=""):
    """The URL of a data: document with a picture of each origin, which name themselves tag, after a piece of HTML."""
    return "data:text/html," + before + "<img src='{A}/%s-self.gif'><img src='{B}/%s-other.gif'>" % (tag, tag)


def frame(url, attributes=""):
    """An iframe of a URL."""
    return '<iframe %s src="%s"></iframe>' % (attributes, url)


def encoded(body):
    """The URL of a data: document of a piece of HTML, which a script's string or an attribute may hold."""
    return "data:text/html," + urllib.parse.quote(body, safe="{}:/")


def moved(before=""):
    """The URL of a data: document that says it was shown, with a picture of each origin, after a piece of HTML."""
    return encoded(before + "<script>console.log('told moved')</script>"
                   "<img src={A}/a-self.gif><img src={B}/a-other.gif>")


def clicked_frame(url):
    """A frame at the page's top left corner, where a click reaches it."""
    return "<body style='margin:0'><iframe style='border:0;width:300px;height:200px' src='%s'></iframe>" % url


def move_top_on_click(url):
    """A page that moves the top-level window to a URL when it is clicked."""
    return ("<body style='margin:0;height:200px' onclick=\"console.log('told click');top.location='%s'\">x" % url)


def visited(leave):
    """The URL of a data: document whose pictures name its visit (window.name keeps it): the first one leaves by a script."""
    return encoded("<body><script>const n=window.name==='seen'?2:1;window.name='seen';"
                   "document.body.innerHTML='<img src={A}/a'+n+'-self.gif><img src={B}/a'+n+'-other.gif>';"
                   "if(n===2)console.log('told visit 2');else onload=()=>setTimeout(()=>{%s},100)</script>" % leave)


def write_blank(window):
    """A script that writes a picture of each origin into the document of a window and says so."""
    return ("%s.document.body.innerHTML='<img src={A}/a-self.gif><img src={B}/a-other.gif>';console.log('told blank')" % window)


def opened(frame_html, before, write="d.open();d.write('two');d.close()"):
    """A page that moves its frame (before), writes into the frame's document at once and says what the frame shows later."""
    return (frame_html + "<script>onload=()=>{const f=document.querySelector('iframe');%s;const d=f.contentDocument;%s;"
            "setTimeout(()=>console.log('told body '+f.contentDocument.body.textContent),900)}</script>" % (before, write))


# A page's script that writes pictures into its frame once that shows an about:blank document.
WATCH_BLANK = ("<script>const f=document.querySelector('iframe');f.onload=()=>{if(f.contentDocument.URL!=='about:blank')return;"
               "f.onload=null;" + write_blank("f.contentWindow") + "}</script>")


# A frame named t that a script appends, so it has no document until something reaches for it.
APPENDED = "<div id=h></div><script>const e=document.createElement('iframe');e.name='t';h.append(e)</script>"


def on_load(script):
    """A script that runs once the document has loaded."""
    return "<script>onload=()=>{%s}</script>" % script


def add_policy(policy):
    """Script that gives the document a policy of a meta element."""
    return ("const m=document.createElement('meta');m.httpEquiv='Content-Security-Policy';"
            "m.content=\"%s\";document.head.append(m);" % policy)


# A frame that moves itself once its document has loaded.
MOVE_SELF = on_load("location='%s'" % moved())
# The frame the pages of the other frames' moves point at.
TARGET = '<iframe name=t src="/plain"></iframe>'
# A sandboxed frame's document: it moves to a data: document, which goes to a page that goes back.
BACK_FIRST = moved("<script>onload=()=>setTimeout(()=>{if(!name.includes('y')){name+='y';location='{A}/back'}},100)</script>")
# The two documents of a frame that a sibling moves: the first one names its pictures by how often it was shown.
SIBLING_FIRST = encoded("<script>window.V=name.includes('v1')?2:1;name='v1';"
                        "document.write('<img src={A}/a'+V+'-self.gif><img src={B}/a'+V+'-other.gif>');"
                        "if(V==1)setTimeout(()=>top.postMessage('go','*'),200)</script>")
SIBLING_SECOND = encoded("<script>onload=()=>setTimeout(()=>history.back(),200)</script>")


# name -> (headers, body): {A} is the pages' origin, {B} the other one.
PAGES = {
    "attribute": (SELF, frame(data("a"))),
    "sandbox": (SELF, frame(data("a"), "sandbox")),
    "none": (NONE, frame(data("a"))),
    "nested": (SELF, frame(data("a", "<iframe srcdoc='<img src={A}/b-self.gif><img src={B}/b-other.gif>'></iframe>"))),
    "free": ({}, frame(data("a"))),
    "script": (SCRIPT, frame("data:text/html,<script>new Image().src='{A}/refused.gif'</script>"
                             "<script nonce=n>new Image().src='{A}/nonce.gif'</script>")),
    "report": (REPORT, frame(data("a", "<script>addEventListener('securitypolicyviolation',"
                                       "e=>console.log('told '+e.disposition+' '+e.effectiveDirective))</script>"))),
    # A policy the page gets once the frame is there is not the frame's.
    "later": ({}, frame(data("a")) + "<script>onload=()=>{const m=document.createElement('meta');"
              "m.httpEquiv='Content-Security-Policy';m.content=\"img-src 'none'\";document.head.append(m)}</script>"),
    # The frame's document moves itself to another, and the page moves a frame of a page without a policy.
    "itself": (SELF, frame("data:text/html,<script>location='data:text/html,"
                           "<img src={A}/a-self.gif><img src={B}/a-other.gif>'</script>")),
    "parent": (SELF, frame("/plain") + "<script>onload=()=>{frames[0].location="
               "'data:text/html,<img src={A}/a-self.gif><img src={B}/a-other.gif>'}</script>"),
    "plain": ({}, "<p>x</p>"),
    # Navigations one agent asks another for (view/remote.c).  A window of the
    # view's agent moves a frame of another agent (remote_navigate).
    "remote-sibling": ({}, frame("{B}/plain") + frame("/remote-mover") + "<script>onload=()=>frames[1].go()</script>"),
    "remote-mover": (NONE, "<script>function go(){parent.frames[0].location='%s'}</script>" % moved()),
    # A link a frame's own agent follows (remote_navigate_own): a download link
    # reached by the keyboard, which moves the frame here where Chromium
    # downloads.
    "remote-link": ({}, clicked_frame("{B}/downloader")),
    "downloader": (NONE, "<body style='margin:0'><a download style='display:block;height:100px' href='%s'>x</a>" % moved()),
    # A frame of another agent moves the top-level window after a click
    # (child_navigate): a data: document is not shown there, a page of the
    # network is.
    "top-data": ({}, clicked_frame("{B}/top-data-mover")),
    "top-data-mover": (NONE, move_top_on_click(moved())),
    "top-network": ({}, clicked_frame("{B}/top-network-mover")),
    "top-network-mover": (NONE, move_top_on_click("{A}/top-moved")),
    "top-moved": ({}, "<script>console.log('told moved')</script><img src={A}/a-self.gif><img src={B}/a-other.gif>"),
    # A frame a script moves to about:blank is under the policies of the
    # document that moved it: its own, not the parent's, or a sibling's.
    "blank-none": ({}, frame("/blank-itself-none") + WATCH_BLANK),
    "blank-self-none": (SELF, frame("/blank-itself-none") + WATCH_BLANK),
    "blank-free": (SELF, frame("/blank-itself-free") + WATCH_BLANK),
    "blank-itself-none": (NONE, on_load("location='about:blank'")),
    "blank-itself-free": ({}, on_load("location='about:blank'")),
    "blank-sibling": ({}, frame("/plain") + frame("/blank-mover") + "<script>onload=()=>frames[1].go()</script>"),
    "blank-mover": (NONE, "<script>function go(){parent.frames[0].location='about:blank';setTimeout(()=>{%s},400)}</script>"
                    % write_blank("parent.frames[0]")),
    # A blocked picture of a blank document is told of once.
    "blank-once": (NONE, frame("about:blank") + on_load(
        "let n=0;frames[0].addEventListener('securitypolicyviolation',()=>n++);"
        "frames[0].document.body.innerHTML='<img src={A}/a-self.gif>';setTimeout(()=>console.log('told count '+n),300)")),
    "blank-moved-once": (NONE, frame("/plain") + on_load(
        "const f=document.querySelector('iframe');f.onload=()=>{if(f.contentDocument.URL!=='about:blank')return;f.onload=null;"
        "let n=0;f.contentWindow.addEventListener('securitypolicyviolation',()=>n++);"
        "f.contentDocument.body.innerHTML='<img src={A}/a-self.gif>';setTimeout(()=>console.log('told count '+n),300)};"
        "f.contentWindow.location='about:blank'")),
    # A frame appended by script, which a link of another frame moves to
    # about:blank: it is under the linking document's policies, not those it
    # was made under.
    "kept-link": ({}, "<a id=a target=t href=about:blank>x</a>" + on_load("a.click()")),
    "kept-link-none": (NONE, "<a id=a target=t href=about:blank>x</a>" + on_load("a.click()")),
    "blank-kept-none": ({}, APPENDED + frame("/kept-link-none") + on_load("setTimeout(()=>{%s},700)" % write_blank("frames.t"))),
    "blank-kept-self": (SELF, APPENDED + frame("/kept-link") + on_load("setTimeout(()=>{%s},700)" % write_blank("frames.t"))),
    # A frame of this origin in a frame of another moves its parent, which the
    # other agent shows, to about:blank.
    "blank-up": ({}, frame("{B}/up-holder") + "<script>setTimeout(()=>{try{%s}catch(e){console.log('told '+e.name)}},2000)</script>"
                 % write_blank("frames[0]")),
    "up-holder": ({}, frame("{A}/up-mover")),
    "up-mover": (NONE, on_load("setTimeout(()=>{parent.location='about:blank'},300)")),
    # What is written after document.open() stays: the navigation asked for is
    # canceled, but a step back in the history is still taken.
    "page-one": ({}, "<p>one</p>"),
    "page-two": ({}, "<p>two</p>"),
    "page-moved": ({}, "<p>moved</p>"),
    "open-blank": ({}, opened("<iframe></iframe>", "f.contentWindow.location='about:blank'")),
    "open-http": ({}, opened("<iframe></iframe>", "f.contentWindow.location='/page-moved'")),
    "open-data": ({}, opened("<iframe></iframe>", "f.contentWindow.location='data:text/html,<p>moved</p>'")),
    "write-http": ({}, opened("<iframe></iframe>", "f.contentWindow.location='/page-moved'", "d.write('two');d.close()")),
    "open-page": ({}, opened(frame("/page-one"), "f.contentWindow.location='/page-moved'")),
    "open-meta": ({}, opened("<iframe></iframe>",
        "const m=f.contentDocument;m.open();m.write('<meta http-equiv=Content-Security-Policy content=\\'img-src http:\\'>');m.close();"
        "f.contentWindow.location='about:blank'")),
    "open-back": ({}, frame("/page-one") + on_load(
        "const f=document.querySelector('iframe');f.onload=()=>{if(!f.contentDocument.URL.endsWith('/page-two'))return;f.onload=null;"
        "f.contentWindow.history.back();const d=f.contentDocument;d.open();d.write('new');d.close();"
        "setTimeout(()=>console.log('told body '+f.contentDocument.body.textContent),900)};"
        "f.contentWindow.location='/page-two'")),
    # A data: document a page goes back to is under what it first took, not the
    # parent's policies or those of the page that went back.
    "going-back": ({}, on_load("setTimeout(()=>history.back(),300)")),
    "going-back-none": (NONE, on_load("setTimeout(()=>history.back(),300)")),
    "going-back-two": ({}, on_load("setTimeout(()=>history.go(-2),300)")),
    "leaver-none": (NONE, on_load("location='%s'" % visited("location='{A}/going-back'"))),
    "leaver-free": ({}, on_load("location='%s'" % visited("location='{A}/going-back'"))),
    "back-own-none": ({}, frame("/leaver-none")),
    "back-self-none": (SELF, frame("/leaver-none")),
    "back-own-free": (SELF, frame("/leaver-free")),
    "back-attribute": (SELF, frame(visited("location='{A}/going-back'"))),
    "back-attribute-none": ({}, frame(visited("location='{A}/going-back-none'"))),
    "back-foreign-none": ({}, frame("{B}/leaver-none")),
    # The entry a fragment added holds it too.
    "leaver-fragment": (NONE, on_load("location='%s'" % visited("location.hash='x';location='{A}/going-back-two'"))),
    "leaver-hash": (NONE, on_load("location='%s'" % visited("location.hash='x';location='{A}/going-back'"))),
    "back-fragment": ({}, frame("/leaver-fragment")),
    "back-fragment-hash": ({}, frame("/leaver-hash")),
    # The same when the top-level window takes the step: after it moved the
    # frame on, after it went back and forward again, and when the document
    # gone back to replaced the first one.  Each visit says it was shown, and
    # the next step waits for what the frame's page tells the top.
    "tells-shown": ({}, on_load("setTimeout(()=>parent.postMessage('next','*'),0)")),
    "leaver-ancestor": (NONE, on_load("location='%s'" % visited("console.log('told visit 1');parent.postMessage('shown','*')"))),
    "back-ancestor": ({}, frame("/leaver-ancestor") +
                      "<script>onmessage=e=>{if(e.data==='shown')frames[0].location='/tells-shown';else history.back()}</script>"),
    "leaver-forward": (NONE, on_load("if(!name)setTimeout(()=>{location='%s'},0);else setTimeout(()=>parent.postMessage('returned','*'),0)"
                                     % visited("console.log('told visit 1');parent.postMessage('shown','*')"))),
    "back-forward": ({}, frame("/leaver-forward") +
                     "<script>onmessage=e=>{if(e.data==='shown')history.back();else frames[0].history.forward()}</script>"),
    "leaver-replaced": (NONE, on_load("location='%s'" % encoded("<script>onload=()=>setTimeout(()=>location.replace('%s'),0)</script>"
                        % visited("console.log('told visit 1');location='{A}/going-back'")))),
    "back-replaced": ({}, frame("/leaver-replaced")),
    # A frame that moves itself is under the policies of its own document, the parent's not added.
    "own-none": ({}, frame("/self-none")),
    "own-self-none": (SELF, frame("/self-none")),
    "own-free": (SELF, frame("/self-free")),
    "self-none": (NONE, MOVE_SELF),
    "self-free": ({}, MOVE_SELF),
    "foreign-none": ({}, frame("{B}/self-none")),
    "foreign-free": (SELF, frame("{B}/self-free")),
    # The same move with the scheme spelled in capitals.
    "foreign-cased": ({}, frame("{B}/self-cased")),
    "self-cased": (NONE, on_load("location='D%s'" % moved()[1:])),
    # A frame moved by a sibling (by its location, by a link, by a function of a frame taken out of the document).
    "sibling": ({}, TARGET + frame("/mover")),
    "mover": (NONE, on_load("parent.frames.t.location='%s'" % moved())),
    "link": ({}, TARGET + frame("/linker")),
    "linker": (NONE, '<a id=a target=t href="%s">x</a>' % moved() + on_load("a.click()")),
    "removed": ({}, TARGET + frame("/keeper", "id=g") +
                on_load("const go=g.contentWindow.go;g.remove();setTimeout(go,50)")),
    # The frame pointed at is asked of the parent when the function runs, once that frame has loaded.
    "keeper": (NONE, "<script>const P=parent;function go(){P.frames.t.location='%s'}</script>" % moved()),
    # A meta element's policy with line breaks, tabs and a second policy behind a comma.
    "odd": ({}, "<head></head><script>" + add_policy("img-src\\n'self'\\t{B}, img-src {A}") +
            "const f=document.createElement('iframe');f.src='%s';document.documentElement.append(f)</script>" % moved()),
    # A frame that goes back to a data: document in the history.
    "sandbox-back": ({}, frame("/sandbox-first", "sandbox=allow-scripts")),
    "sandbox-first": (NONE, on_load("location='%s'" % BACK_FIRST)),
    "back": (NONE, on_load("setTimeout(()=>history.back(),100)")),
    "back-sibling": (SELF, frame(SIBLING_FIRST, "name=t") + frame("/returner", "id=s") +
                     "<script>onmessage=()=>s.contentWindow.go()</script>"),
    "returner": ({}, "<script>function go(){parent.frames[0].location='%s'}</script>" % SIBLING_SECOND),
    # A policy the page gets after its script moved the frame is not the frame's.
    "late-meta": ({}, "<head></head>" + frame("/plain") +
                  on_load("frames[0].location='%s';" % moved() + add_policy("img-src 'none'"))),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *arguments):
        pass

    def do_GET(self):
        name = self.path[1:]
        headers, body, kind = {}, b"", "text/plain"
        if name.endswith(".gif"):
            with open(LOG_FILE, "a") as log:
                log.write(name[:-4] + "\n")
            body, kind = PICTURE, "image/gif"
        elif name in PAGES:
            headers, text = PAGES[name]
            for index, mark in enumerate(("{A}", "{B}")):
                text = text.replace(mark, "http://127.0.0.1:%d" % servers[index].server_port)
            body, kind = ("<!DOCTYPE html>" + text).encode(), "text/html; charset=utf-8"
        self.send_response(200)
        for key, value in dict(headers, **{"Content-Type": kind, "Cache-Control": "no-store"}).items():
            self.send_header(key, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


servers = [http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) for side in range(2)]
threading.Thread(target=servers[1].serve_forever, daemon=True).start()
with open(PORT_FILE, "w") as file:
    file.write("%d\n" % servers[0].server_port)
servers[0].serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "browser-data-frame-policy-host-test: FAIL (server)"; exit 1; }

# Shows a page and compares the pictures it asked for, and what its frame was told of, with what is expected.
check() { # PAGE EXPECTED [OPTION...]
	page=$1
	expected=$2
	shift 2
	: > "$work/requests"
	timeout 60 "$browser" --run --threads "$@" "http://127.0.0.1:$port/$page" > "$work/$page.out" 2>&1
	seen=$( { sort "$work/requests"; grep -o 'told .*' "$work/$page.out" | sort -u; } | tr '\n' ' ')
	if [ "$seen" = "$expected" ]; then
		echo "ok   $page: $seen"
	else
		echo "FAIL $page: $seen (${expected}expected)"
		failed=1
	fi
}
check attribute "a-self "
check sandbox "a-self "
check none ""
check nested "a-self b-self "
check free "a-other a-self "
check script "nonce "
check report "a-other a-self told report img-src "
check later "a-other a-self "
check itself "a-self "
check parent "a-self "
check own-none "told moved "
check own-self-none "told moved "
check own-free "a-other a-self told moved "
check foreign-none "told moved "
check foreign-free "a-other a-self told moved "
check foreign-cased "told moved "
check sibling "told moved "
check link "told moved "
check removed "told moved "
check odd "a-self told moved "
check sandbox-back "told moved "
check back-sibling "a1-self a2-self "
check late-meta "a-other a-self told moved "
check remote-sibling "told moved "
check remote-link "told moved " --click=50,180 --key=Tab,Enter
check top-data "told click " --follow=1 --click=50,50
check top-network "a-other a-self told click told moved " --follow=1 --click=50,50
check blank-none "told blank "
check blank-self-none "told blank "
check blank-free "a-other a-self told blank "
check blank-sibling "told blank "
check blank-once "told count 1 "
check blank-moved-once "told count 1 "
check blank-kept-none "told blank "
check blank-kept-self "a-other a-self told blank "
check blank-up "told blank "
check open-blank "told body two "
check open-http "told body two "
check open-data "told body two "
check write-http "told body two "
check open-page "told body two "
check open-meta "told body two "
check open-back "told body one "
check back-own-none "told visit 2 "
check back-self-none "told visit 2 "
check back-own-free "a1-other a1-self a2-other a2-self told visit 2 "
check back-attribute "a1-self a2-self told visit 2 "
check back-attribute-none "a1-other a1-self a2-other a2-self told visit 2 "
check back-foreign-none "told visit 2 "
check back-fragment "told visit 2 "
check back-fragment-hash "told visit 2 "
check back-ancestor "told visit 1 told visit 2 "
check back-forward "told visit 1 told visit 2 "
check back-replaced "told visit 1 told visit 2 "
if [ "$failed" -eq 0 ]; then
	echo "browser-data-frame-policy-host-test: PASS"
	exit 0
fi
echo "browser-data-frame-policy-host-test: FAIL"
exit 1
