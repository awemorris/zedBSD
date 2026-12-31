// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
// What the AudioWorklet pages share.  Each check prints RES PASS name or RES FAIL name why on the console, and RES DONE
// when the page ran to the end.
var alive = setInterval(function () {}, 100);
function check(name, ok, why) { console.log(ok ? 'RES PASS ' + name : 'RES FAIL ' + name + ' ' + why); }
function is(name, got, want) { check(name, got === want, 'got ' + got); }
function done() { clearInterval(alive); console.log('RES DONE'); }
function run(body) {
  body().then(done, function (e) { console.log('RES FAIL threw ' + e + ' ' + (e && e.stack)); done(); });
}
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function offline(rate) { return new OfflineAudioContext(1, 128, rate || 48000); }
// What a promise came to, as text; 'pending' when it has not settled within the time.
function outcome(promise, ms) {
  var settled = promise.then(function (v) { return v === undefined ? 'resolved' : 'resolved ' + v; },
    function (e) { return e.name + (e instanceof DOMException ? ' DOMException' : ''); });
  return Promise.race([settled, wait(ms || 8000).then(function () { return 'pending'; })]);
}
// A function that gives the next message of a context's worklet port, or 'none' after a while.
function inbox(context) {
  var box = [], want = [];
  context.audioWorklet.port.onmessage = function (e) {
    if (want.length) want.shift()(e.data);
    else box.push(e.data);
  };
  return function () {
    if (box.length) return Promise.resolve(box.shift());
    return new Promise(function (r) {
      var timer = setTimeout(function () { r('none'); }, 8000);
      want.push(function (data) { clearTimeout(timer); r(data); });
    });
  };
}
