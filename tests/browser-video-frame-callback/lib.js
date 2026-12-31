// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
// Prints one line of a test, and the value or the error of a call (a promise's too).
function out(n, v) { console.log('TT ' + n + ' = ' + String(v).split('\n').join('\\n')); }
function bad(e) { return e && e.constructor.name + (e.name !== e.constructor.name ? '/' + e.name : '') + ': ' + e.message; }
function t(n, f) { var v; try { v = f(); } catch (e) { v = 'THROW ' + bad(e); } out(n, v); }
function wait(ms) { return new Promise(function (f) { setTimeout(f, ms); }); }
function on(target, type) { return new Promise(function (f) { target.addEventListener(type, f, { once: true }); }); }
// A sound of silence of a count of seconds: 8000 Hz, one channel, 8 bits, as a data: URL.
function silence(seconds) {
  var n = seconds * 8000, b = new Uint8Array(44 + n), v = new DataView(b.buffer), i, s = '';
  function tag(at, text) { for (var k = 0; k < 4; k++) b[at + k] = text.charCodeAt(k); }
  tag(0, 'RIFF'); v.setUint32(4, 36 + n, true); tag(8, 'WAVE'); tag(12, 'fmt '); v.setUint32(16, 16, true); v.setUint16(20, 1, true); v.setUint16(22, 1, true);
  v.setUint32(24, 8000, true); v.setUint32(28, 8000, true); v.setUint16(32, 1, true); v.setUint16(34, 8, true); tag(36, 'data'); v.setUint32(40, n, true);
  for (i = 44; i < b.length; i++) b[i] = 128;
  for (i = 0; i < b.length; i += 4096) s += String.fromCharCode.apply(null, b.subarray(i, i + 4096));
  return 'data:audio/wav;base64,' + btoa(s);
}
function ids(list) { return list ? '[' + Array.from(list, function (c) { return c.id || c.text; }).join(',') + ']' : String(list); }
function cueText(c) { return [c.id, c.startTime, c.endTime, c.pauseOnExit, c.vertical, c.snapToLines, c.line, c.position, c.size, c.align, JSON.stringify(c.text)].join('|'); }
