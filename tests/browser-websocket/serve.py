# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
"""Serves the files of a directory and WebSocket scenarios on one port, and over TLS on a second one:
serve.py DIR PORT [TLS_PORT CERT_AND_KEY_PEM]."""
import base64, hashlib, json, os, socket, ssl, struct, sys, threading, time, urllib.parse

DIR, PORT = sys.argv[1], int(sys.argv[2])
HEADERS = {}
LOG = {}          # what the client sent on the last connection of each key (?k=)
KINDS = {'.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.png': 'image/png'}

def take(s, n):
    b = b''
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c:
            raise EOFError
        b += c
    return b

def read_frame(s):
    a, b = take(s, 2)
    n = b & 127
    if n == 126: n = struct.unpack('>H', take(s, 2))[0]
    elif n == 127: n = struct.unpack('>Q', take(s, 8))[0]
    mask = take(s, 4) if b & 128 else None
    data = take(s, n)
    if mask:
        key = int.from_bytes((mask * (n // 4 + 1))[:n], 'big') if n else 0
        data = (int.from_bytes(data, 'big') ^ key).to_bytes(n, 'big') if n else b''
    return a >> 7, a >> 4 & 7, a & 15, bool(b & 128), data

def frame(op, data=b'', fin=1, rsv=0, mask=False):
    n = len(data)
    h = bytes([fin << 7 | rsv << 4 | op])
    m = 128 if mask else 0
    h += bytes([m | n]) if n < 126 else bytes([m | 126]) + struct.pack('>H', n) if n < 65536 else bytes([m | 127]) + struct.pack('>Q', n)
    return h + (b'\0\0\0\0' if mask else b'') + data

def close(code=None, reason=b''):
    return frame(8, b'' if code is None else struct.pack('>H', code) + reason)

def note(q, text):
    LOG.setdefault(q.get('k', ''), []).append(text)

def listen(s, q, echo=True, answer=True, ended=False):
    """Echoes messages, answers a close, and notes every frame until the end."""
    while True:
        try:
            fin, rsv, op, masked, data = read_frame(s)
        except (EOFError, OSError) as e:
            note(q, 'end'); return
        if op == 8:
            note(q, 'close %s %s' % (struct.unpack('>H', data[:2])[0] if len(data) > 1 else 'none', data[2:].decode('utf-8', 'replace')))
            if answer:
                s.sendall(frame(8, data)); return
            if ended: return
            continue
        note(q, 'fin%d rsv%d op%d %s %d%s' % (fin, rsv, op, 'masked' if masked else 'plain', len(data), ' ' + data.decode('latin-1') if op > 8 else ''))
        if op == 9: s.sendall(frame(10, data))
        elif op == 10 and not ended: s.sendall(frame(1, b'pong ' + data))
        elif echo and op in (1, 2): s.sendall(frame(op, data, fin))
        elif echo and op == 0: s.sendall(frame(op, data, fin))

def scenario(s, path, q, lines):
    want = dict((l.split(':', 1)[0].strip().lower(), l.split(':', 1)[1].strip()) for l in lines[1:] if ':' in l)
    accept = base64.b64encode(hashlib.sha1((want.get('sec-websocket-key', '') + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode()
    head = ['HTTP/1.1 101 Switching Protocols', 'Upgrade: websocket', 'Connection: Upgrade', 'Sec-WebSocket-Accept: ' + accept]
    name = path[4:]
    if name == 'status': head = ['HTTP/1.1 %s No' % q['s'], 'Content-Length: 2', 'Location: /ws/echo', '', 'no']
    if name == 'badaccept': head[3] = 'Sec-WebSocket-Accept: AAAAAAAAAAAAAAAAAAAAAAAAAAA='
    if name == 'noaccept': del head[3]
    if name == 'noupgrade': del head[1]
    if name == 'noconnection': del head[2]
    if name == 'case': head[1:3] = ['upgrade:   WebSocket', 'connection: keep-alive, UPGRADE']
    if name == 'garbage': s.sendall(b'hello\r\n\r\n'); return
    if name == 'hang': time.sleep(1.5)
    if 'p' in q: head.append('Sec-WebSocket-Protocol: ' + q['p'])
    if 'e' in q: head.append('Sec-WebSocket-Extensions: ' + q['e'])
    if 'c' in q: head.append('Set-Cookie: ' + q['c'])
    first = b''
    if name == 'early': first = frame(1, b'early') + frame(1, 'é'.encode())
    if name == 'interim': first = b''; s.sendall(b'HTTP/1.1 100 Continue\r\n\r\n')
    s.sendall(('\r\n'.join(head) + ('\r\n\r\n' if name != 'status' else '')).encode() + first)
    if name == 'status': return
    if name in ('echo', 'case', 'early', 'hang', 'interim'): listen(s, q)
    elif name == 'log': s.sendall(frame(1, json.dumps(LOG.get(q.get('of', ''), [])).encode())); listen(s, {'k': 'x'})
    elif name == 'headers':
        s.sendall(frame(1, '\n'.join(l for l in lines if l).encode())); listen(s, q)
    elif name == 'frag':
        s.sendall(frame(1, b'a\xc3', 0)); time.sleep(.05); s.sendall(frame(9, b'in')); s.sendall(frame(0, b'\xa9b', 0) + frame(0, b'', 0) + frame(0, b'c'))
        s.sendall(frame(2, b'\1\2', 0) + frame(0, b'\3')); s.sendall(frame(1, b'') + frame(2, b'')); listen(s, q)
    elif name == 'bytes':
        for b in frame(9, b'xy') + frame(1, '€'.encode()) + frame(2, bytes(range(200))):
            s.sendall(bytes([b])); time.sleep(.001)
        s.sendall(close(4000, 'é'.encode()))
        listen(s, q, answer=False, ended=True)
    elif name == 'raw':
        s.sendall(bytes.fromhex(q['x'])); listen(s, q, answer=False, ended=True)
    elif name == 'close':
        if 'm' in q: s.sendall(frame(1, q['m'].encode()))
        s.sendall(close(int(q['s']) if 's' in q else None, q.get('r', '').encode())); listen(s, q, answer=False, ended=True)
    elif name == 'drop': time.sleep(.1)
    elif name == 'reset':
        time.sleep(.1); s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
    elif name == 'mute': listen(s, q, echo=False, answer=False)
    elif name == 'late':          # answers a close only after two messages
        try:
            while True:
                f = read_frame(s)
                if f[2] == 8: s.sendall(frame(1, b'after close')); time.sleep(.1); s.sendall(frame(8, f[4])); return
        except (EOFError, OSError): pass
    elif name == 'big':
        s.sendall(frame(int(q.get('op', '1')), b'z' * int(q['n']))); listen(s, q)
    elif name == 'many':
        s.sendall(b''.join(frame(1, str(i).encode()) for i in range(int(q['n'])))); listen(s, q)
    elif name == 'slowread':
        time.sleep(1); listen(s, q)
    elif name == 'deaf': time.sleep(60)          # reads nothing at all

def serve(s):
    try:
        b = b''
        while b'\r\n\r\n' not in b:
            c = s.recv(65536)
            if not c: return
            b += c
        lines = b.split(b'\r\n\r\n')[0].decode('latin-1').split('\r\n')
        target = lines[0].split(' ')[1]
        path, _, query = target.partition('?')
        q = dict(urllib.parse.parse_qsl(query))
        if path.startswith('/ws/'): return scenario(s, path, q, lines)
        name = os.path.basename(path)
        if name == 'slow.png': time.sleep(float(query or 6))
        try: body = open(os.path.join(DIR, name), 'rb').read(); status = '200 OK'
        except OSError: body = b''; status = '404 Not Found'
        extra = ''.join('%s: %s\r\n' % (k, v) for k, v in HEADERS.get(name, []))
        s.sendall(('HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %d\r\nConnection: close\r\n%s\r\n' % (status, KINDS.get(os.path.splitext(name)[1], 'text/plain'), len(body), extra)).encode() + body)
    except (OSError, EOFError): pass
    finally: s.close()

if os.path.exists(os.path.join(DIR, 'headers.json')): HEADERS = json.load(open(os.path.join(DIR, 'headers.json')))

def accept(port, context):
    listener = socket.create_server(('127.0.0.1', port))
    while True:
        c, _ = listener.accept()
        c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        threading.Thread(target=begin, args=(c, context), daemon=True).start()

def begin(c, context):
    if context is not None:
        try: c = context.wrap_socket(c, server_side=True)
        except OSError: return
    serve(c)

if len(sys.argv) > 4:
    secure = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    secure.load_cert_chain(sys.argv[4])
    threading.Thread(target=accept, args=(int(sys.argv[3]), secure), daemon=True).start()
accept(PORT, None)
