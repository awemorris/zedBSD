// Prints one line of a test, and the value or the error of a call.
function out(n, v) { console.log('TT ' + n + ' = ' + String(v).split('\n').join('\\n')); }
function t(n, f) { var v; try { v = f(); } catch (e) { v = 'THROW ' + e.constructor.name + (e.name !== e.constructor.name ? '/' + e.name : '') + ': ' + e.message; } out(n, v); }
function pairs(form, submitter) { return Array.from(submitter ? new FormData(form, submitter) : new FormData(form)).map(function (p) { return p[0] + '=' + (typeof p[1] === 'string' ? p[1] : 'File(' + p[1].name + ',' + p[1].size + ')'); }).join('&'); }
function flags(v) { var a = []; for (var k in v) if (v[k] === true) a.push(k); return a.join(','); }
