// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
var HOME = location.host; if (!HOME) try { HOME = parent.location.host; } catch (e) { HOME = document.baseURI.split('/')[2] || '-'; }
// Prints one line of a test; at() is a short name of a value.
function out(n, v) { console.log('TT ' + n + ' = ' + String(v).split(HOME).join('HOST').split('wss://HOST').join('ws://HOST')); }
function t(n, f) { var v; try { v = f(); } catch (e) { v = 'THROW ' + e.constructor.name + (e.name !== e.constructor.name ? '/' + e.name : '') + ': ' + e.message; } out(n, v); }
var W = (location.protocol === 'https:' ? 'wss://' : 'ws://') + HOME + '/ws/';
// Opens a socket and tells every event of it; ends with done().
function watch(name, url, protocols, on, done) {
  var s = protocols === undefined ? new WebSocket(url) : new WebSocket(url, protocols), log = [];
  ['open', 'message', 'error', 'close'].forEach(function (k) {
    s.addEventListener(k, function (e) {
      var d = k;
      if (k === 'message') d += ' ' + (typeof e.data === 'string' ? JSON.stringify(e.data.length > 60 ? e.data.length : e.data) : Object.prototype.toString.call(e.data) + (e.data.size !== undefined ? e.data.size : e.data.byteLength));
      if (k === 'close') d += ' ' + [e.code, JSON.stringify(e.reason), e.wasClean];
      log.push(d + ' rs' + s.readyState);
      if (on && on[k]) on[k](s, e);
      if (k === 'close') { out(name, log.join(' | ')); if (done) done(); }
    });
  });
  return s;
}
// Runs steps one after another; each takes a function to call at its end.
function steps(list) { var i = 0; (function next() { if (i < list.length) list[i++](next); else out('end', 1); })(); }
