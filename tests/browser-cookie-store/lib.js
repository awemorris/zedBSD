// Prints one line of a test, and the value or the error of a call (a promise's too).
function out(n, v) { console.log('TT ' + n + ' = ' + String(v).split('\n').join('\\n')); }
function bad(e) { return e && e.constructor.name + (e.name !== e.constructor.name ? '/' + e.name : '') + ': ' + e.message; }
function t(n, f) { var v; try { v = f(); } catch (e) { v = 'THROW ' + bad(e); } out(n, v); }
async function a(n, f) { var v; try { v = await f(); } catch (e) { v = 'REJECT ' + bad(e); } out(n, v); }
function show(c) { return c === null ? 'null' : JSON.stringify(c, function (k, v) { return k === 'expires' && typeof v === 'number' ? 'T' + Math.round((v - Date.now()) / 1000 / 100) * 100 : v; }); }
function clear() { document.cookie.split('; ').forEach(function (p) { var n = p.split('=')[0]; document.cookie = n + '=; max-age=0'; document.cookie = n + '=; max-age=0; path=/'; }); }
function wait(ms) { return new Promise(function (f) { setTimeout(f, ms); }); }
