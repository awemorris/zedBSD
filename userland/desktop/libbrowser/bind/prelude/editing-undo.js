// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The undo and redo of the user's edits of a text control or an editing host, kept for the window: one history of both.  The
  // engine records each edit of a control as it makes it (page/form.c), editing.js the changes it makes to the DOM of a host,
  // the engine asks which element's edit comes next (page/history-edit.c) and has it taken back or made again.  Only the
  // built-ins taken before any script of the page ran are used.  record is what editing.js tells each change of the DOM to
  // while a host's edit is being made, else null; hold keeps the moves of the selection editing makes itself from closing an
  // entry, and moved closes the host's one when the selection moves otherwise.
  var UNDO = { __proto__: null, note: function () { }, next: function () { return null; }, restore: function () { return null; },
               begin: function () { return null; }, end: function () { }, hold: function () { }, moved: function () { }, record: null };
  if (typeof g.Node === 'function' && typeof g.Element === 'function' && typeof g.HTMLInputElement === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var CONNECTED = getter(g.Node.prototype, 'isConnected'), OWNER = getter(g.Node.prototype, 'ownerDocument'),
        NAME = getter(g.Element.prototype, 'localName'), INPUT_TYPE = getter(g.HTMLInputElement.prototype, 'type');
    // The edits of the engine that can join the entry before (BIND_EDIT_*).
    var INSERT = 0, BACKWARD = 1, FORWARD = 2, PARAGRAPH = 3, LINE_BREAK = 4, CUT = 5, INSERT_HTML = 6, WORD_BACKWARD = 7, PASTE = 9,
        COMPOSE = 10, AROUND = 11, PASTE_HTML = 12, BOLD = 15, STRIKE = 18, PASTE_HTML_ALONE = 19;
    // The changes of the DOM an entry of a host records: a text written in part, a node put in, a node taken out.
    var WRITE = 0, PUT = 1, PULL = 2;
    var TEXT_CONTENT = getter(g.Node.prototype, 'textContent');
    // The most entries the two lists hold together, and the most units of text (an entry counts its texts and a little more).
    var ENTRIES = 1000, UNITS = 8 * 1024 * 1024, OVERHEAD = 64;

    // The two lists, the newest at the end and the oldest at head; total is what both hold, and opened the entry the next edit
    // may join.
    var undos = list(), redos = list(), total = 0, opened = null;
    // The host's edit being made (null for none), and the depth of the edits' own moves of the selection and of an undo's
    // changes of the DOM.
    var current = null, inside = 0, applying = 0;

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

    function cost(s) { return (s.host ? s.units : s.del.length + s.ins.length) + OVERHEAD; }
    function typeOf(e) { return NAME(e) === 'textarea' ? 'textarea' : INPUT_TYPE(e); }
    function clearRedos() { while (size(redos) > 0) total -= cost(pop(redos)); }
    // Whether an entry's element is in the document and has been since the entry's first edit: one taken out has nothing to
    // undo or redo, should it come back (as in Chromium).
    function stayed(s) { return CONNECTED(s.element) && native.removals(s.element) === s.removals; }
    // Lets go of the entries of elements that left the document, so that they are not kept alive.
    function sweep() {
      var rest = list(), i, s;
      for (i = undos.head; i < undos.items.length; i++) {
        s = undos.items[i];
        if (stayed(s)) push(rest, s);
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
        s = { __proto__: null, element: element, type: type, serial: serial, at: at, del: removed, ins: inserted, start: start, end: end, backward: backward, last: kind,
              removals: native.removals(element) };
        push(undos, s);
        total += cost(s);
        opened = s;
      }
      s.last = kind;
      bound();
    };
    // ---- The edits of an editing host: each entry lists the changes of the DOM its edits made, with the selection before the
    // first and after the last.

    // The recorder editing.js calls while a host's edit is made: the changes within the host are kept.
    var recorder = {
      __proto__: null,
      wrote: function (text, offset, removed, inserted) {
        if (EDITING.within(current.host, text)) push(current.ops, { __proto__: null, kind: WRITE, n: text, o: offset, del: removed, ins: inserted });
      },
      put: function (node, parent) {
        if (EDITING.PARENT(node) === parent && EDITING.within(current.host, parent))
          push(current.ops, { __proto__: null, kind: PUT, n: node, p: parent, next: EDITING.NEXT(node), prev: EDITING.PREVIOUS(node) });
      },
      pulled: function (node, parent, next, prev) {
        if (EDITING.within(current.host, parent))
          push(current.ops, { __proto__: null, kind: PULL, n: node, p: parent, next: next, prev: prev });
      }
    };
    // What an op counts toward the history's size.
    function weight(op) {
      var text;
      if (op.kind === WRITE) return op.del.length + op.ins.length;
      if (op.kind === PUT) return OVERHEAD;
      text = EDITING.isText(op.n) ? EDITING.DATA(op.n) : TEXT_CONTENT(op.n);
      return OVERHEAD + (text === null ? 0 : text.length);
    }
    // Adds an op to an entry.  A write inside what the last op wrote joins it, so that typing, and a composition's updates,
    // keep one op.
    function add(s, op) {
      var last = top(s.ops), at, more;
      if (op.kind === WRITE && last !== null && last.kind === WRITE && last.n === op.n && op.o >= last.o &&
          op.o + op.del.length <= last.o + last.ins.length) {
        at = op.o - last.o;
        if (at === last.ins.length) {
          last.ins += op.ins;
          s.units += op.ins.length;
          total += op.ins.length;
          return;
        }
        if (STRING_SLICE(last.ins, at, at + op.del.length) === op.del) {
          more = op.ins.length - op.del.length;
          last.ins = STRING_SLICE(last.ins, 0, at) + op.ins + STRING_SLICE(last.ins, at + op.del.length);
          s.units += more;
          total += more;
          return;
        }
      }
      push(s.ops, op);
      more = weight(op);
      s.units += more;
      total += more;
    }
    // Whether every change an entry made leaves the DOM as it was (a composition typed and taken out again).
    function idle(s) {
      var i, op;
      for (i = s.ops.head; i < s.ops.items.length; i++) {
        op = s.ops.items[i];
        if (op.kind !== WRITE || op.del !== op.ins) return false;
      }
      return true;
    }
    // Whether an edit of a kind goes into the entry open before; over says that it ends a composition, and composing that it
    // is made while the input method composes.
    function goesOn(s, kind, composing) {
      if (kind === INSERT || kind === LINE_BREAK || kind === FORWARD || kind === PARAGRAPH || kind === COMPOSE) return true;
      if (kind === BACKWARD) return s.last === BACKWARD || s.last === WORD_BACKWARD;
      if (kind === AROUND) return composing;
      return false;
    }
    function closes(s, kind, over) {
      if (kind === CUT || kind === PASTE || kind === PASTE_HTML || kind === PASTE_HTML_ALONE || kind === INSERT_HTML || (kind >= BOLD && kind <= STRIKE)) return true;
      if (kind === PARAGRAPH) return s.typed;
      return kind === COMPOSE && over;
    }
    // Makes the entry of a finished edit of a host, or adds it to the open one.  text is the text typed or composed; flag says
    // for a composition that it is over, and for a deletion of an input method that it composes.
    function finish(frame, kind, text, flag) {
      var s = opened, ops = frame.ops, typed, i;
      if (size(ops) === 0) {
        // A commit of the text already composed changes nothing, yet closes the entry.
        if (kind === COMPOSE && flag && s !== null && s.host && s.element === frame.host) opened = null;
        return;
      }
      clearRedos();
      if (s === null || !s.host || s !== top(undos) || s.element !== frame.host || !stayed(s) || !goesOn(s, kind, flag)) {
        sweep();
        s = { __proto__: null, host: true, element: frame.host, ops: list(), before: frame.before, after: null, typed: false, last: kind, units: 0,
              removals: native.removals(frame.host) };
        push(undos, s);
        total += cost(s);
      }
      opened = s;
      for (i = ops.head; i < ops.items.length; i++) add(s, ops.items[i]);
      s.after = SELECTION.ends(g.document);
      s.last = kind;
      typed = (kind === INSERT || kind === COMPOSE) && typeof text === 'string' && text !== '';
      if (typed) s.typed = true;
      if (kind === COMPOSE && flag && idle(s)) {
        total -= cost(pop(undos));
        opened = null;
        return;
      }
      if (closes(s, kind, flag)) opened = null;
      bound();
    }
    // The frame of an edit of a host; null for one made inside another, or by the page's code while an undo runs.
    UNDO.begin = function (host) {
      if (current !== null || applying !== 0) return null;
      current = { __proto__: null, host: host, ops: list(), before: SELECTION.ends(g.document) };
      inside++;
      UNDO.record = recorder;
      return current;
    };
    UNDO.end = function (frame, kind, text, flag) {
      if (frame === null || frame !== current) return;
      current = null;
      UNDO.record = null;
      inside--;
      finish(frame, kind, text, flag);
    };
    UNDO.hold = function (step) { inside += step; };
    UNDO.moved = function () {
      if (inside !== 0 || applying !== 0) return;
      if (opened !== null && opened.host) opened = null;
      // A format held for the caret (editing-format, read after this part) goes with the move.
      if (EDITING.forget) EDITING.forget();
    };

    // Puts a node of an undone or redone op back where it was, when its parent and it are still where that can be done.
    function insert(host, op) {
      var n = op.n, p = op.p;
      if (EDITING.PARENT(n) || !EDITING.within(host, p) || EDITING.within(n, p)) return;
      if (op.next !== null && EDITING.PARENT(op.next) === p) EDITING.put(p, n, op.next);
      else if (op.prev !== null && EDITING.PARENT(op.prev) === p) EDITING.put(p, n, EDITING.NEXT(op.prev));
      else if (op.next === null) EDITING.put(p, n, null);
      else if (op.prev === null) EDITING.put(p, n, EDITING.FIRST(p));
    }
    function take(op) {
      if (EDITING.PARENT(op.n) === op.p) EDITING.pull(op.n);
    }
    // Writes the inserted (the removed) characters of a text in place of the others, by place alone.
    function rewrite(host, op, redo) {
      var count = redo ? op.del.length : op.ins.length, string = redo ? op.ins : op.del;
      if (EDITING.within(host, op.n) && op.o + count <= EDITING.length(op.n)) EDITING.write(op.n, op.o, count, string);
    }
    function carry(host, op, redo) {
      if (op.kind === WRITE) rewrite(host, op, redo);
      else if ((op.kind === PUT) === !!redo) insert(host, op);
      else take(op);
    }
    // Whether a boundary of the selection still names a place in the host.
    function fits(host, node, offset) {
      var count = 0, c;
      if (!node || !EDITING.within(host, node)) return false;
      if (EDITING.isText(node)) count = EDITING.length(node);
      else for (c = EDITING.FIRST(node); c; c = EDITING.NEXT(c)) count++;
      return offset <= count;
    }
    function select(host, e) {
      var at;
      if (e === null) return;
      if (fits(host, e[0], e[1]) && fits(host, e[2], e[3])) {
        SELECTION.span(g.document, e[0], e[1], e[2], e[3]);
        return;
      }
      at = EDITING.canonical(host, host, 0);
      SELECTION.put(g.document, at[0], at[1]);
    }
    // Takes an entry of a host back (redo: makes it again); a host no longer edited keeps its content.
    function restoreHost(s, redo) {
      var host = s.element, ops = s.ops, saved = current, i;
      if (!EDITING.editableAt(host, host)) return;
      current = null;
      UNDO.record = null;
      applying++;
      try {
        for (i = 0; i < size(ops); i++) {
          // An op the page's own code makes fail is passed over.
          try { carry(host, ops.items[redo ? ops.head + i : ops.items.length - 1 - i], redo); } catch (e) { }
        }
        select(host, redo ? s.after : s.before);
      } finally {
        applying--;
        current = saved;
        if (saved !== null) UNDO.record = recorder;
      }
    }

    // The element whose edit the next undo (redo: the next redo) takes, or null.  An entry whose element left the document,
    // even one that came back, or whose control became another type of one, is gone.
    UNDO.next = function (document, redo) {
      var l = redo ? redos : undos, s;
      while ((s = top(l)) !== null) {
        if (stayed(s) && OWNER(s.element) === document && (s.host || typeOf(s.element) === s.type)) return s.element;
        total -= cost(s);
        if (opened === s) opened = null;
        pop(l);
      }
      return null;
    };
    // Takes the next edit back (redo: makes it again) and moves it to the other list; the element, or null when another came next.
    UNDO.restore = function (element, redo) {
      var l = redo ? redos : undos, s = top(l), caret;
      if (s === null || s.element !== element || !stayed(s)) return null;
      pop(l);
      push(redo ? undos : redos, s);
      opened = null;
      if (s.host) {
        restoreHost(s, redo);
      } else if (redo) {
        caret = s.at + s.ins.length;
        native.controlRestore(element, s.at, s.del.length, s.ins, caret, caret, false, s.serial);
      } else {
        native.controlRestore(element, s.at, s.ins.length, s.del, s.start, s.end, s.backward, s.serial);
      }
      return element;
    };
  })();
