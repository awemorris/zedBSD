// The lines the page notes, printed as they are noted, and what a node is.
var log = [];
function out(n, v) { console.log('TT ' + n + ' = ' + String(v).split('\n').join('\\n')); }
function say(s) { log.push(s); }
function flush(n) { log.forEach(function (l, i) { out(n + ' ' + i, l); }); if (!log.length) out(n, 'nothing'); log = []; }
function named(n) { return n === null ? 'null' : n.nodeType === 3 ? '"' + n.data.trim() + '"' : n.id ? '#' + n.id : n.nodeName.toLowerCase(); }
window.onerror = function (m, f, l, c, e) { say('error ' + (e ? e.name + ': ' + e.message : m)); return true; };
// Defines an element that notes every call of its life.
function life(name, more) {
  var C = class extends HTMLElement {
    static get observedAttributes() { return ['a', 'b']; }
    constructor() {
      super();
      say('new ' + name + ' attributes ' + this.attributes.length + ' connected ' + this.isConnected + ' parent ' + named(this.parentNode) + ' children ' + this.childNodes.length);
      Promise.resolve().then(function () { say('microtask of new ' + name); });
      if (more && more.made) more.made.call(this);
    }
    connectedCallback() {
      say('in ' + named(this) + ' parent ' + named(this.parentNode) + ' children ' + this.childNodes.length + ' next ' + named(this.nextSibling) + ' ' + document.readyState);
      Promise.resolve().then(() => { say('microtask of in ' + named(this) + ' children ' + this.childNodes.length); });
      if (more && more.connected) more.connected.call(this);
    }
    disconnectedCallback() { say('out ' + named(this)); }
    attributeChangedCallback(n, o, v) { say(name + ' ' + n + ': ' + o + ' to ' + v + ' has ' + this.attributes.length + ' connected ' + this.isConnected); }
    hello() { return 'hello ' + this.id; }
  };
  customElements.define(name, C);
  return C;
}
