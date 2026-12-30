#!/bin/sh
# Checks large downloads over HTTP/2: a 300 MB link download and a small
# fetch share one connection, the small one ending first; and a streamed
# request whose client takes nothing for a while is held back without the
# loader growing, then comes whole (the loader give test against this server).
# The server is python3-h2 over TLS with a CA made for the run.
# Last line: browser-download-h2-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-download-h2-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-download-h2}
name=browser-download-h2-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
/usr/bin/python3 -I -c 'import h2' 2>/dev/null || { echo "$name: FAIL (no python3-h2)"; exit 1; }
mkdir -p "$work/tls" || exit 1

# The run's own CA and the server's certificate for 127.0.0.1.
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -keyout "$work/tls/ca.key" -out "$work/tls/ca.pem" \
    -subj "/CN=browser test CA" -addext "basicConstraints=critical,CA:TRUE" \
    -addext "keyUsage=critical,keyCertSign,cRLSign" 2>/dev/null &&
    printf '%s\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n' "subjectAltName=IP:127.0.0.1" > "$work/tls/good.ext" &&
    openssl req -newkey rsa:2048 -nodes -keyout "$work/tls/good.key" -out "$work/tls/good.csr" -subj "/CN=browser test" 2>/dev/null &&
    openssl x509 -req -in "$work/tls/good.csr" -CA "$work/tls/ca.pem" -CAkey "$work/tls/ca.key" -CAcreateserial -days 2 \
        -extfile "$work/tls/good.ext" -out "$work/tls/good.pem" 2>/dev/null || { echo "$name: FAIL (certificates)"; exit 1; }

# The loader test's program (its own cases run too).
sh tests/browser-loader-give-host-test.sh "$work/give" > "$work/give.log" 2>&1 || { echo "$name: FAIL (loader give test, see $work/give.log)"; exit 1; }

cat > "$work/run.py" <<'PY'
import hashlib, os, select, socket, ssl, subprocess, sys, tempfile, threading
import h2.config, h2.connection, h2.events

browser, work, give = sys.argv[1], sys.argv[2], sys.argv[3]
MEGA = 1024 * 1024
LARGE = 300 * MEGA
# The bytes of the browser's download, and of the loader test's stream (its own pattern, whose period is 251 * 256).
block = bytes(range(256)) * 4096
stream = bytes((i * 7 + i // 251) & 255 for i in range(251 * 256)) * 17
order = []
connections = []
page = (b'<!DOCTYPE html><meta charset=utf-8><script>var a = document.createElement("a"); a.href = "/big";'
        b' a.download = "big.bin"; a.click(); setTimeout(function () { fetch("/small").then(function (r) { return r.text(); })'
        b'.then(function (t) { console.log("SMALL " + t); }); }, 100);</script>')


def body_of(path):
    if path == '/big':
        return block, LARGE, [(':status', '200'), ('content-type', 'application/octet-stream'),
                              ('content-disposition', 'attachment; filename=big.bin'), ('content-length', str(LARGE))]
    if path == '/stream':
        return stream, 200 * MEGA, [(':status', '200'), ('content-type', 'application/octet-stream'),
                                    ('content-length', str(200 * MEGA))]
    if path == '/small':
        return b'small', 5, [(':status', '200'), ('content-type', 'text/plain'), ('content-length', '5')]
    if path == '/index.html':
        return page, len(page), [(':status', '200'), ('content-type', 'text/html'), ('content-length', str(len(page)))]
    return b'', 0, [(':status', '404'), ('content-length', '0')]


def serve(raw, context):
    try:
        sock = context.wrap_socket(raw, server_side=True)
    except (ssl.SSLError, OSError):
        return
    connection = h2.connection.H2Connection(h2.config.H2Configuration(client_side=False, header_encoding='utf-8'))
    connection.initiate_connection()
    sock.sendall(connection.data_to_send())
    number = len(connections)
    connections.append(number)
    going = {}
    try:
        while True:
            sent = False
            for sid in list(going):
                data, size, at, path = going[sid]
                room = min(connection.local_flow_control_window(sid), 16384, size - at)
                if room <= 0 and at < size:
                    continue
                start = at % len(data)
                room = min(room, len(data) - start)
                connection.send_data(sid, data[start:start + room], end_stream=at + room == size)
                sent = True
                going[sid] = (data, size, at + room, path)
                if at + room == size:
                    order.append(path)
                    del going[sid]
            out = connection.data_to_send()
            if out:
                sock.sendall(out)
            if sock.pending() == 0:
                ready = select.select([sock], [], [], 0 if sent else 1)[0]
                if not ready:
                    continue
            got = sock.recv(65536)
            if not got:
                return
            for event in connection.receive_data(got):
                if isinstance(event, h2.events.RequestReceived):
                    path = dict(event.headers)[':path']
                    data, size, headers = body_of(path)
                    connection.send_headers(event.stream_id, headers, end_stream=size == 0)
                    if size:
                        going[event.stream_id] = (data, size, 0, path)
                elif isinstance(event, h2.events.StreamReset):
                    going.pop(event.stream_id, None)
    except (OSError, ssl.SSLError, h2.exceptions.ProtocolError):
        return


context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(work + '/tls/good.pem', work + '/tls/good.key')
context.set_alpn_protocols(['h2'])
listener = socket.socket()
listener.bind(('127.0.0.1', 0))
listener.listen(8)
base = 'https://127.0.0.1:%d' % listener.getsockname()[1]


def accept():
    while True:
        raw, _ = listener.accept()
        threading.Thread(target=serve, args=(raw, context), daemon=True).start()


threading.Thread(target=accept, daemon=True).start()
failed = 0


def check(label, holds, told):
    global failed
    if not holds:
        print('FAIL %s: %r' % (label, told))
        failed += 1


folder = tempfile.mkdtemp(prefix='run.', dir=work)
command = [browser, '--run', '--threads', '--settle-ms=3000', '--ca-file=' + work + '/tls/ca.pem', '--downloads=' + folder,
           base + '/index.html']
result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=240)
lines = result.stdout.decode('utf-8', 'replace').splitlines()
total = hashlib.sha256()
for at in range(0, LARGE, len(block)):
    total.update(block)
digest = hashlib.sha256()
size = 0
names = sorted(os.listdir(folder))
if names == ['big.bin']:
    path = os.path.join(folder, 'big.bin')
    with open(path, 'rb') as handle:
        while True:
            piece = handle.read(MEGA)
            if not piece:
                break
            digest.update(piece)
            size += len(piece)
    os.truncate(path, 0)
check('download saved', names == ['big.bin'] and size == LARGE and digest.hexdigest() == total.hexdigest(), [names, size, lines])
check('small fetched', 'SMALL small' in lines, lines)
check('small ended first', [p for p in order if p in ('/big', '/small')] == ['/small', '/big'], order)
check('one connection', len(connections) == 1, connections)

held = subprocess.run([give, base + '/stream', work + '/tls/ca.pem'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=150)
told = held.stdout.decode('utf-8', 'replace').splitlines()
print('\n'.join(told))
check('held stream', held.returncode == 0, told)

print('failed', failed)
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work" "$work/give/test"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
