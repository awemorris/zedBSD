// Prints one line of a test, and the value or the error of a call (a promise's too).
function out(n, v) { console.log('TT ' + n + ' = ' + String(v).split('\n').join('\\n')); }
function bad(e) { return e && e.constructor.name + (e.name !== e.constructor.name ? '/' + e.name : '') + ': ' + e.message; }
function t(n, f) { var v; try { v = f(); } catch (e) { v = 'THROW ' + bad(e); } out(n, v); }
var KEYS = ['protocol', 'username', 'password', 'hostname', 'port', 'pathname', 'search', 'hash'];
// The components of a pattern that are not "*", each as NAME:TEXT; a "!" ends it if the pattern has a group with a regular expression.
function shape(p) { return KEYS.filter(function (k) { return p[k] !== '*'; }).map(function (k) { return k + ':' + JSON.stringify(p[k]); }).join(' ') + (p.hasRegExpGroups ? ' !' : ''); }
// A result: each component whose input is not "" or that has groups, as NAME:INPUT{GROUPS}.
function found(r) {
  return r === null ? 'null' : KEYS.map(function (k) {
    var c = r[k], g = Object.keys(c.groups).map(function (n) { return n + '=' + (c.groups[n] === undefined ? 'undefined' : JSON.stringify(c.groups[n])); }).join(',');
    return c.input === '' && (g === '' || g === '0=""') ? '' : k + ':' + JSON.stringify(c.input) + (g && g !== '0=' + JSON.stringify(c.input) ? '{' + g + '}' : '');
  }).filter(Boolean).join(' ');
}
// One pattern (the arguments of the constructor), then what it finds in each input (a string, an object, or an array of the arguments of exec).
function row(name, args) {
  var p, i = 2, a = arguments;
  t(name, function () { p = Reflect.construct(URLPattern, args); return shape(p); });
  if (p) for (; i < a.length; i++) (function (input) { t(name + ' ' + JSON.stringify(input), function () { return found(p.exec.apply(p, Array.isArray(input) ? input : [input])); }); })(a[i]);
}
function path(text) { row('path ' + text, [{ pathname: text }].concat()); }
