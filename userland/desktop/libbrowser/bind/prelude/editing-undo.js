// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The undo and redo of the user's edits of a text control, kept for the window: the engine records each edit as it makes it
  // (page/form.c), asks which element's edit comes next (page/history-edit.c) and has it taken back or made again.  editing.js's
  // hook calls these.  Only the built-ins taken before any script of the page ran are used.
  var UNDO = { note: function () { }, next: function () { return null; }, restore: function () { return null; } };
  if (typeof g.Node === 'function' && typeof g.Element === 'function' && typeof g.HTMLInputElement === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var CONNECTED = getter(g.Node.prototype, 'isConnected'), OWNER = getter(g.Node.prototype, 'ownerDocument'),
        NAME = getter(g.Element.prototype, 'localName'), INPUT_TYPE = getter(g.HTMLInputElement.prototype, 'type');
    // The edits of the engine that can join the entry before (BIND_EDIT_*).
    var INSERT = 0, BACKWARD = 1, FORWARD = 2, LINE_BREAK = 4, WORD_BACKWARD = 7, COMPOSE = 10;
    // The most entries the two lists hold together, and the most units of text (an entry counts its texts and a little more).
    var ENTRIES = 1000, UNITS = 8 * 1024 * 1024, OVERHEAD = 64;

    // The two lists, the newest at the end and the oldest at head; total is what both hold, and opened the entry the next edit
    // may join.
    var undos = list(), redos = list(), total = 0, opened = null;

    function list() { return { __proto__: null, items: [], head: 0 }; }
    function size(l) { return l.items.length - l.head; }
    // Appends without a setter a page may have put on Array.prototype.
    function push(l, s) { REFLECT_DEFINE_PROPERTY(l.items, l.items.length, { __proto__: null, value: s, writable: true, enumerable: true, configurable: true }); }
    function top(l) { return size(l) > 0 ? l.items[l.items.length - 1] : null; }
    function pop(l) {
      var s = l.items[l.items.length - 1];
      l.items.length -= 1;
      if (l.items.length <= l.head) { l.items = []; l.head = 0; }
      return s;
    }
    // Takes the oldest entry off, moving the rest down only when half of the list is empty.
    function shift(l) {
      var s = l.items[l.head], rest, i;
      l.items[l.head] = null;
      l.head++;
      if (l.head * 2 > l.items.length) {
        rest = list();
        for (i = l.head; i < l.items.length; i++) push(rest, l.items[i]);
        l.items = rest.items;
        l.head = 0;
      }
      return s;
    }

    function cost(s) { return s.del.length + s.ins.length + OVERHEAD; }
    function typeOf(e) { return NAME(e) === 'textarea' ? 'textarea' : INPUT_TYPE(e); }
    function clearRedos() { while (size(redos) > 0) total -= cost(pop(redos)); }
    // Lets go of the entries of elements out of the document, so that they are not kept alive.
    function sweep() {
      var rest = list(), i, s;
      for (i = undos.head; i < undos.items.length; i++) {
        s = undos.items[i];
        if (CONNECTED(s.element)) push(rest, s);
        else total -= cost(s);
      }
      undos = rest;
    }
    // Keeps the history within its bounds: the oldest entries go first, and everything when the newest alone is too much.
    function bound() {
      while (size(undos) > 1 && (size(undos) + size(redos) > ENTRIES || total > UNITS)) total -= cost(shift(undos));
      if (total > UNITS) { undos = list(); redos = list(); total = 0; opened = null; }
    }
    // Adds an edit to an entry when the two read as one: typing goes on where it ended, Delete takes what follows, and
    // Backspace takes what precedes in an entry that only removed.
    function join(s, kind, at, removed, inserted) {
      var before = cost(s);
      if (kind === INSERT || kind === LINE_BREAK || kind === COMPOSE) {
        if (removed !== '' || at !== s.at + s.ins.length) return false;
        s.ins += inserted;
      } else if (kind === FORWARD) {
        if (at !== s.at + s.ins.length) return false;
        s.del += removed;
      } else if (kind === BACKWARD) {
        if ((s.last !== BACKWARD && s.last !== WORD_BACKWARD) || s.ins !== '' || at + removed.length !== s.at) return false;
        s.del = removed + s.del;
        s.at = at;
      } else {
        return false;
      }
      total += cost(s) - before;
      return true;
    }

    // One edit of a text control: removed gave way to inserted at the offset at; start, end and backward are the selection it
    // found, and open says that the selection had not moved since the edit before.
    UNDO.note = function (element, kind, at, removed, inserted, start, end, backward, serial, open) {
      var type = typeOf(element), s = opened, joined = false;
      clearRedos();
      if (open && s !== null && s === top(undos) && s.element === element && s.serial === serial && s.type === type) joined = join(s, kind, at, removed, inserted);
      if (!joined) {
        sweep();
        s = { __proto__: null, element: element, type: type, serial: serial, at: at, del: removed, ins: inserted, start: start, end: end, backward: backward, last: kind };
        push(undos, s);
        total += cost(s);
        opened = s;
      }
      s.last = kind;
      bound();
    };
    // The element whose edit the next undo (redo: the next redo) takes, or null.  An entry whose element left the document, or
    // whose control became another type of one, is gone.
    UNDO.next = function (document, redo) {
      var l = redo ? redos : undos, s;
      while ((s = top(l)) !== null) {
        if (CONNECTED(s.element) && OWNER(s.element) === document && typeOf(s.element) === s.type) return s.element;
        total -= cost(s);
        if (opened === s) opened = null;
        pop(l);
      }
      return null;
    };
    // Takes the next edit back (redo: makes it again) and moves it to the other list; the element, or null when another came next.
    UNDO.restore = function (element, redo) {
      var l = redo ? redos : undos, s = top(l), caret;
      if (s === null || s.element !== element) return null;
      pop(l);
      push(redo ? undos : redos, s);
      opened = null;
      if (redo) {
        caret = s.at + s.ins.length;
        native.controlRestore(element, s.at, s.del.length, s.ins, caret, caret, false, s.serial);
      } else {
        native.controlRestore(element, s.at, s.ins.length, s.del, s.start, s.end, s.backward, s.serial);
      }
      return element;
    };
  })();
