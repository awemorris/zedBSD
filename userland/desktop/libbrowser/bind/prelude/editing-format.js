// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The formatting of what is selected in a rich editing host (contenteditable): bold, italic, underline and strike-through
  // put on as elements (b, i, u, strike) and taken off again.  The DOM is changed only through put, pull and write, so that the
  // history records it; an element whose attributes would change is replaced by a copy made whole outside the document, and a
  // new element is put into the document empty and filled there.  Only the built-ins taken before any script of the page ran
  // are used.  A format asked for at a caret, or had by the text an edit takes out, is held for the text typed next.
  if (EDITING.put && EDITING.shell && typeof g.HTMLElement === 'function' && typeof g.CSSStyleDeclaration === 'function') (function () {
    var isText = EDITING.isText, isElement = EDITING.isElement, isBlock = EDITING.isBlock, within = EDITING.within,
        style = EDITING.style, length = EDITING.length, drawn = EDITING.drawn, childAt = EDITING.childAt,
        editableAt = EDITING.editableAt, put = EDITING.put, pull = EDITING.pull, write = EDITING.write, follow = EDITING.follow,
        shell = EDITING.shell;
    var PARENT = EDITING.PARENT, FIRST = EDITING.FIRST, NEXT = EDITING.NEXT, PREVIOUS = EDITING.PREVIOUS,
        DATA = EDITING.DATA, NAME = EDITING.NAME, OWNER = EDITING.OWNER, CREATE_ELEMENT = EDITING.CREATE_ELEMENT,
        CREATE_TEXT = EDITING.CREATE_TEXT;
    var ATTRIBUTE_NAMES = UNCURRY(g.Element.prototype.getAttributeNames), GET_ATTRIBUTE = UNCURRY(g.Element.prototype.getAttribute),
        SET_ATTRIBUTE = UNCURRY(g.Element.prototype.setAttribute), REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var HTML_STYLE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLElement.prototype, 'style').get);
    var STYLE_PROTO = g.CSSStyleDeclaration.prototype;
    var VALUE = UNCURRY(STYLE_PROTO.getPropertyValue), SET_PROPERTY = UNCURRY(STYLE_PROTO.setProperty),
        REMOVE_PROPERTY = UNCURRY(STYLE_PROTO.removeProperty);
    var SET_CSS_TEXT = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(STYLE_PROTO, 'cssText').set);
    var PARSE_FLOAT = parseFloat;
    var HTML_NS = 'http://www.w3.org/1999/xhtml';
    // The lines text-decoration-line can name, in the order they are written back.
    var LINES = ['underline', 'overline', 'line-through'];
    // The first and the last of the formatting edits (BIND_EDIT_BOLD and _STRIKE).
    var BOLD = 15, STRIKE = 18;
    // The format held for the text typed next, {host, ends, values}: values says true or false for each edit it decides, the
    // others staying as they are around the caret; it holds while the selection is at ends.  null for none.
    var pending = null;
    // The formats by the engine's edit (BIND_EDIT_BOLD, _ITALIC, _UNDERLINE and _STRIKE): the elements that give it, the one
    // made to put it on, the property that shows it (and the name its computed value is read by, as a computed declaration does
    // not answer the prototype's getPropertyValue), the word of a line, and whether a span with "normal" takes it away.
    var FORMATS = { __proto__: null,
      15: { __proto__: null, names: { __proto__: null, 'b': 1, 'strong': 1 }, make: 'b', property: 'font-weight', computed: 'fontWeight', word: null, plain: true },
      16: { __proto__: null, names: { __proto__: null, 'i': 1, 'em': 1 }, make: 'i', property: 'font-style', computed: 'fontStyle', word: null, plain: true },
      17: { __proto__: null, names: { __proto__: null, 'u': 1 }, make: 'u', property: 'text-decoration-line', computed: 'textDecorationLine', word: 'underline', plain: false },
      18: { __proto__: null, names: { __proto__: null, 's': 1, 'strike': 1 }, make: 'strike', property: 'text-decoration-line', computed: 'textDecorationLine', word: 'line-through', plain: false } };

    // ---- What a text shows and which element gives it.

    // Whether the text of an element is drawn with the format; a line is not inherited, so it is looked for up to the host.
    function has(host, element, f) {
      var value, e;
      if (f.word !== null) {
        for (e = element; e; e = PARENT(e)) {
          if (STRING_INDEX_OF(style(e)[f.computed], f.word) >= 0) return true;
          if (e === host) break;
        }
        return false;
      }
      value = style(element)[f.computed];
      if (f.property === 'font-weight') return PARSE_FLOAT(value) >= 600;
      return value === 'italic' || STRING_INDEX_OF(value, 'oblique') === 0;
    }
    // Whether an element itself gives the format, by its name or its style attribute; a link's underline is its own.
    function carries(element, f) {
      var value;
      if (ELEMENT_NAMESPACE(element) !== HTML_NS) return false;
      if (f.names[NAME(element)] === 1) return true;
      if (NAME(element) === 'a') return false;
      value = VALUE(HTML_STYLE(element), f.property);
      if (value === '') return false;
      return f.word === null || STRING_INDEX_OF(value, f.word) >= 0;
    }
    // The next node in the host's tree order that is not inside a node; null at the host's end.
    function after(host, node) {
      for (; node && node !== host; node = PARENT(node)) if (NEXT(node)) return NEXT(node);
      return null;
    }
    // The shown texts of the host that are inside a range [start, offset, end, offset], in order; none for a caret.
    function texts(host, t) {
      var list = nodeArray(), stop, node;
      if (t[0] === t[2] && t[1] === t[3]) return list;
      if (isText(t[2])) stop = t[3] > 0 ? after(host, t[2]) : t[2];
      else stop = childAt(t[2], t[3]) || after(host, t[2]);
      if (isText(t[0])) node = t[1] < length(t[0]) ? t[0] : follow(host, t[0]);
      else node = childAt(t[0], t[1]) || after(host, t[0]);
      for (; node && node !== stop; node = follow(host, node))
        if (isText(node) && editableAt(host, node) && drawn(node)) list[list.length] = node;
      return list;
    }
    // The outermost inline element around a node (itself, for an element) that gives the format, within its block; null for none.
    function carrier(host, node, f) {
      var found = null, e;
      for (e = isElement(node) ? node : PARENT(node); e && e !== host && !isBlock(e) && editableAt(host, e); e = PARENT(e))
        if (carries(e, f)) found = e;
      return found;
    }
    // Whether the format is on a node as an edit puts it: a line only by an element of its own, so that a link's underline is
    // not taken for it.
    function state(host, node, f) {
      if (f.plain) return has(host, isText(node) ? PARENT(node) : node, f);
      return carrier(host, node, f) !== null;
    }

    // ---- Changing the DOM.

    // Splits the texts at the ends of the range, so that the list holds whole texts; the end first, as both ends may be in one.
    function isolate(list, t) {
      var last = list[list.length - 1], first = list[0], made;
      if (last === t[2] && t[3] < length(last)) {
        made = CREATE_TEXT(OWNER(last), STRING_SLICE(DATA(last), t[3]));
        put(PARENT(last), made, NEXT(last));
        write(last, t[3], length(last) - t[3], '');
      }
      if (first === t[0] && t[1] > 0) {
        made = CREATE_TEXT(OWNER(first), STRING_SLICE(DATA(first), t[1]));
        put(PARENT(first), made, NEXT(first));
        write(first, t[1], length(first) - t[1], '');
        list[0] = made;
      }
    }
    // Leaves what comes before a node within top in the elements that are there, moving the node and what follows it into
    // copies of them; gives the element that holds the node in top's place.
    function splitBefore(node, top) {
      var e = PARENT(node), copy, c, next;
      while (e) {
        if (PREVIOUS(node)) {
          copy = shell(e, false);
          put(PARENT(e), copy, NEXT(e));
          for (c = node; c; c = next) {
            next = NEXT(c);
            if (!put(copy, c, null)) break;
          }
          node = copy;
        } else {
          node = e;
        }
        if (e === top) break;
        e = PARENT(node);
      }
      return node;
    }
    // Moves what follows a node within top into copies of the elements after them; gives the element that keeps the node.
    function splitAfter(node, top) {
      var e = PARENT(node), copy, c;
      while (e) {
        if (NEXT(node)) {
          copy = shell(e, false);
          put(PARENT(e), copy, NEXT(e));
          while ((c = NEXT(node))) if (!put(copy, c, null)) break;
        }
        node = e;
        if (e === top) break;
        e = PARENT(node);
      }
      return node;
    }
    // What stands in for an element the format is taken off: a span with its other attributes for an element that gives it by
    // its name, else a copy of the element, in either case without the format in its style.
    function without(element, f) {
      var copy, names, i, text, declared, lines, kept;
      if (f.names[NAME(element)] === 1) {
        copy = CREATE_ELEMENT(OWNER(element), 'span');
        names = ATTRIBUTE_NAMES(element);
        for (i = 0; i < names.length; i++) {
          if (names[i] === 'style') continue;
          // A name the parser took and setAttribute does not is dropped.
          try { SET_ATTRIBUTE(copy, names[i], GET_ATTRIBUTE(element, names[i])); } catch (e) { }
        }
        // Set through the CSSOM, which the page's content security policy does not stop.
        text = GET_ATTRIBUTE(element, 'style');
        if (text !== null) SET_CSS_TEXT(HTML_STYLE(copy), text);
      } else {
        copy = shell(element, true);
      }
      declared = HTML_STYLE(copy);
      if (f.word === null) {
        REMOVE_PROPERTY(declared, f.property);
      } else {
        lines = VALUE(declared, f.property);
        kept = '';
        for (i = 0; i < LINES.length; i++)
          if (LINES[i] !== f.word && STRING_INDEX_OF(lines, LINES[i]) >= 0) kept += (kept === '' ? '' : ' ') + LINES[i];
        if (kept !== '') {
          SET_PROPERTY(declared, f.property, kept, '');
        } else {
          // Both, as taking one alone leaves the other parts of the shorthand.
          REMOVE_PROPERTY(declared, 'text-decoration');
          REMOVE_PROPERTY(declared, f.property);
        }
      }
      if (GET_ATTRIBUTE(copy, 'style') === '') REMOVE_ATTRIBUTE(copy, 'style');
      return copy;
    }
    // Takes the format off one element: a span left with no attribute is taken away, its children staying.
    function strip(element, f) {
      var copy = without(element, f), parent = PARENT(element), c;
      if (!parent) return;
      if (NAME(copy) === 'span' && ATTRIBUTE_NAMES(copy).length === 0) {
        while ((c = FIRST(element))) if (!put(parent, c, element)) break;
      } else {
        put(parent, copy, element);
        while ((c = FIRST(element))) if (!put(copy, c, null)) break;
      }
      if (!FIRST(element)) pull(element);
    }
    // Takes the format off the listed texts: each element that gives it is split so that it holds listed texts alone, then
    // stripped.
    function remove(host, list, f) {
      var i, j, c, piece, tries;
      for (i = 0; i < list.length; i++) {
        // Bounded, as a custom element's callback runs while the elements move and may put them back.
        for (tries = 0; tries < 64; tries++) {
          c = carrier(host, list[i], f);
          if (!c) break;
          for (j = i; j + 1 < list.length && within(c, list[j + 1]); j++) { }
          piece = splitBefore(list[i], c);
          piece = splitAfter(list[j], piece);
          strip(piece, f);
        }
      }
    }
    // Whether an inline element holds no other shown text than the listed ones from at on: the place in the list after the
    // ones it holds, else -1.
    function whole(host, element, list, at) {
      var node;
      if (isBlock(element) || style(element).display === 'none' || !editableAt(host, element)) return -1;
      for (node = follow(element, element); node; node = follow(element, node)) {
        if (isText(node)) {
          if (node === list[at]) at++;
          else if (drawn(node)) return -1;
        } else if (isElement(node) && (isBlock(node) || !editableAt(host, node))) {
          return -1;
        }
      }
      return at;
    }
    // Extends the run that ends at a node over the siblings after it that hold the listed texts from next on: the last node
    // of the run and the place in the list after its texts.
    function extend(host, list, from, next) {
      var to = from, node, held;
      for (node = NEXT(from); node && next < list.length; node = NEXT(node)) {
        if (isText(node)) {
          if (node === list[next]) {
            next++;
            to = node;
          } else if (drawn(node)) {
            break;
          }
          continue;
        }
        if (!isElement(node)) continue;
        held = whole(host, node, list, next);
        if (held < 0) break;
        // An element with no text of the list (a br, a picture) is taken in only when a listed text follows it.
        if (held > next) {
          next = held;
          to = node;
        }
      }
      return { __proto__: null, to: to, next: next };
    }
    // The siblings that one new element takes, starting with the listed text at i: an element around that text is taken
    // instead only when the run can go on after it.
    function runAt(host, list, i) {
      var tried = nodeArray(), e, k, run;
      if (i > 0) {
        for (e = PARENT(list[i]); e && e !== host && !within(e, list[i - 1]) && whole(host, e, list, i) >= 0; e = PARENT(e))
          tried[tried.length] = e;
        for (k = tried.length - 1; k >= 0; k--) {
          run = extend(host, list, tried[k], whole(host, tried[k], list, i));
          if (run.to !== tried[k]) return { __proto__: null, from: tried[k], to: run.to, next: run.next };
        }
      }
      run = extend(host, list, list[i], i + 1);
      return { __proto__: null, from: list[i], to: run.to, next: run.next };
    }
    // Whether a sibling of a new element is one it can be joined with: the same element, with no attributes, edited.
    function joinable(host, node, wrapper) {
      return !!node && isElement(node) && NAME(node) === NAME(wrapper) && ELEMENT_NAMESPACE(node) === HTML_NS &&
             ATTRIBUTE_NAMES(node).length === 0 && editableAt(host, node);
    }
    // Joins a new element with the like ones beside it.
    function merge(host, wrapper) {
      var beside = PREVIOUS(wrapper), first, c;
      if (joinable(host, beside, wrapper)) {
        first = FIRST(wrapper);
        while ((c = FIRST(beside))) if (!put(wrapper, c, first)) break;
        if (!FIRST(beside)) pull(beside);
      }
      beside = NEXT(wrapper);
      if (joinable(host, beside, wrapper)) {
        while ((c = FIRST(beside))) if (!put(wrapper, c, null)) break;
        if (!FIRST(beside)) pull(beside);
      }
    }
    // Puts the format on the listed texts that do not show it (takes it off the ones that show it, by a span that says
    // "normal").
    function wrap(host, list, f, on) {
      var shown = nodeArray(), i, k, run, needed, wrapper, node, next;
      // Read before anything moves, as a moved text is styled by its new place.
      for (i = 0; i < list.length; i++) shown[i] = has(host, PARENT(list[i]), f);
      for (i = 0; i < list.length; i = run.next) {
        run = runAt(host, list, i);
        needed = false;
        for (k = i; k < run.next; k++) if (shown[k] !== on) needed = true;
        if (!needed || (!on && !f.plain)) continue;
        if (on) {
          wrapper = CREATE_ELEMENT(OWNER(host), f.make);
        } else {
          wrapper = CREATE_ELEMENT(OWNER(host), 'span');
          SET_PROPERTY(HTML_STYLE(wrapper), f.property, 'normal', '');
        }
        put(PARENT(run.from), wrapper, run.from);
        for (node = run.from; node; node = next) {
          next = NEXT(node);
          if (!put(wrapper, node, null) || node === run.to) break;
        }
        if (on) merge(host, wrapper);
      }
    }

    // ---- The formatting of a range.

    // Puts the format on (takes it off) the shown texts of a range: the texts, or null when there is nothing to change.
    function change(host, t, f, on) {
      var list = texts(host, t), i;
      if (list.length === 0) return null;
      // A line that no element gives (a link's) cannot be taken off.
      if (!on && !f.plain) {
        for (i = 0; i < list.length; i++) if (carrier(host, list[i], f)) break;
        if (i === list.length) return null;
      }
      isolate(list, t);
      // Taken off first when putting on too, so that no element is left inside the new one.
      remove(host, list, f);
      wrap(host, list, f, on);
      return list;
    }

    // ---- The format held for the text typed next.

    // The values held for the host's caret where it is now; null for none.
    function current(host) {
      var now;
      if (pending === null || pending.host !== host) return null;
      now = SELECTION.ends(g.document);
      return now !== null && SELECTION.same(pending.ends, now) ? pending.values : null;
    }
    // Holds the values for the selection where it is; nothing when there is none.
    function hold(host, values) {
      var ends = SELECTION.ends(g.document);
      pending = ends === null ? null : { __proto__: null, host: host, ends: ends, values: values };
    }
    // The key at a caret turns its format over for the text typed next, as it would be typed there now (a link's underline
    // counting here, so that the key takes it off).
    function turn(host, kind, t) {
      var old = current(host), values = { __proto__: null }, now, k;
      if (old !== null) for (k = BOLD; k <= STRIKE; k++) if (old[k] !== undefined) values[k] = old[k];
      now = values[kind] !== undefined ? values[kind] : has(host, isText(t[0]) ? PARENT(t[0]) : t[0], FORMATS[kind]);
      values[kind] = !now;
      hold(host, values);
    }
    // What the text an edit puts in is to be formatted as, read before the range is taken out: at a caret what is held there,
    // else the format of the first shown text of the range; null for no say.  Nothing is held after it.
    function wanted(host, t) {
      var values = null, list, k;
      if (t[0] === t[2] && t[1] === t[3]) {
        values = current(host);
      } else {
        list = texts(host, t);
        if (list.length > 0) {
          values = { __proto__: null };
          for (k = BOLD; k <= STRIKE; k++) values[k] = state(host, list[0], FORMATS[k]);
        }
      }
      pending = null;
      return values;
    }
    // Holds the values for the caret an edit left, unless what is typed there would have them anyway.
    function expect(host, values) {
      var ends = SELECTION.ends(g.document), k;
      pending = null;
      if (ends === null) return;
      for (k = BOLD; k <= STRIKE; k++) {
        if (values[k] !== undefined && state(host, ends[0], FORMATS[k]) !== values[k]) {
          hold(host, values);
          return;
        }
      }
    }
    function forget() { pending = null; }
    // Puts the values on the size characters typed before a boundary and gives the boundary after them.
    function dress(host, at, size, values) {
      var t = [at[0], at[1] - size, at[0], at[1]], k, list, last;
      for (k = BOLD; k <= STRIKE; k++) {
        if (values[k] === undefined || state(host, t[0], FORMATS[k]) === values[k]) continue;
        list = change(host, t, FORMATS[k], values[k]);
        if (list === null) continue;
        // The texts were split, so that the typed ones are whole; the page's own code may have taken them away.
        last = list[list.length - 1];
        if (!within(host, last)) return at;
        t = [last, 0, last, length(last)];
      }
      return [t[2], t[3]];
    }

    // ---- What execCommand's queries ask.

    // How the selection has the format of an edit: {all, some}, all for every shown text of it and some for a part only; at a
    // caret, what is held there or what is around it.  null where the selection is in no host that can be edited.
    function query(kind) {
      var points = SELECTION.points(g.document), host, t, list, values, f = FORMATS[kind], element, count = 0, i;
      if (!points) return null;
      host = SELECTION.host(points[0]);
      if (!host) return null;
      // Reading the range leaves a held format as it is.
      UNDO.hold(1);
      try { t = EDITING.plan(host, kind); } finally { UNDO.hold(-1); }
      if (!t) return null;
      list = texts(host, t);
      if (list.length === 0) {
        values = current(host);
        if (values !== null && values[kind] !== undefined) return { __proto__: null, all: values[kind], some: false };
        element = isText(t[0]) ? PARENT(t[0]) : t[0];
        return { __proto__: null, all: has(host, element, f), some: false };
      }
      for (i = 0; i < list.length; i++) if (has(host, PARENT(list[i]), f)) count++;
      return { __proto__: null, all: count === list.length, some: count > 0 && count < list.length };
    }

    // ---- The formatting key.

    // Carries out a formatting edit on the range the selection gives, keeping the selection on the same texts and its direction;
    // at a caret the format is held for the text typed next.  false when the DOM was not changed.
    function format(host, kind, t) {
      var f = FORMATS[kind], ends, points, list, on, backward, a, b, i;
      if (t[0] === t[2] && t[1] === t[3]) {
        turn(host, kind, t);
        return false;
      }
      pending = null;
      ends = SELECTION.ends(g.document);
      points = SELECTION.points(g.document);
      backward = !!ends && !!points && !SELECTION.same(ends, points);
      list = texts(host, t);
      if (list.length === 0) return false;
      // Taken off only when every text shows it.
      on = false;
      for (i = 0; i < list.length; i++) if (!has(host, PARENT(list[i]), f)) on = true;
      list = change(host, t, f, on);
      if (list === null) return false;
      a = list[0];
      b = list[list.length - 1];
      // The page's own code may have taken the texts away.
      if (within(host, a) && within(host, b)) {
        if (backward) SELECTION.span(g.document, b, length(b), a, 0);
        else SELECTION.span(g.document, a, 0, b, length(b));
      }
      return true;
    }

    EDITING.format = format;
    // What an edit that types or takes out text (editing.js) does with the held format.
    EDITING.wanted = wanted; EDITING.dress = dress; EDITING.expect = expect; EDITING.forget = forget;
    // What typing with a format held and execCommand use of this part.
    EDITING.formatting = { __proto__: null, FORMATS: FORMATS, has: has, texts: texts, change: change, pending: current, query: query };
  })();
