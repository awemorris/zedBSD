// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Selection, getSelection() of Window and Document: the window's document has one selection, empty or holding one live Range (the object a
  // script gave to addRange, or one made here) and its direction; the Range's own repair keeps it right through the changes of the tree.
  // What clipboard.js asks of the selection of a document: the node its focus is in (or null), its text and HTML, and to select everything.
  // editing.js asks it too for the selection's ends, puts the caret where an edit left it and moves it for the keys.
  var SELECTION = { focus: function () { return null; }, text: function () { return ''; }, html: function () { return ''; }, all: function () { }, rendered: null, modify: null,
                    points: function () { return null; }, put: function () { }, span: function () { }, move: function () { },
                    range: function () { return null; }, host: function () { return null; }, pointer: null, unit: null, atomic: null,
                    anchor: function () { return null; }, ends: function () { return null; }, same: function () { return false; } };
  if (typeof g.Range === 'function' && typeof g.AbstractRange === 'function' && typeof g.Document === 'function' && typeof g.ShadowRoot === 'function') (function () {
    var TOKEN = {}, AR = g.AbstractRange.prototype, R = g.Range.prototype;
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var START_NODE = getter(AR, 'startContainer'), START_OFFSET = getter(AR, 'startOffset'), END_NODE = getter(AR, 'endContainer'),
        END_OFFSET = getter(AR, 'endOffset'), COLLAPSED = getter(AR, 'collapsed');
    var SET_START = UNCURRY(R.setStart), SET_END = UNCURRY(R.setEnd), RANGE_COLLAPSE = UNCURRY(R.collapse), SELECT_CONTENTS = UNCURRY(R.selectNodeContents),
        RANGE_STRING = UNCURRY(R.toString), COMMON_ANCESTOR = getter(R, 'commonAncestorContainer'), CREATE_RANGE = UNCURRY(g.Document.prototype.createRange), ROOT = UNCURRY(g.Node.prototype.getRootNode),
        ELEMENT_FOCUS = g.HTMLElement ? UNCURRY(g.HTMLElement.prototype.focus) : null;
    var COMPARE_POINT = UNCURRY(R.comparePoint), INTERSECTS = UNCURRY(R.intersectsNode), DELETE_CONTENTS = UNCURRY(R.deleteContents),
        NODE_TYPE = getter(g.Node.prototype, 'nodeType'), PARENT_NODE = getter(g.Node.prototype, 'parentNode'),
        PREVIOUS_SIBLING = getter(g.Node.prototype, 'previousSibling'), DATA_LENGTH = getter(g.CharacterData.prototype, 'length'),
        FIRST_CHILD = getter(g.Node.prototype, 'firstChild'), OWNER = getter(g.Node.prototype, 'ownerDocument'),
        SHADOW_ACTIVE = getter(g.ShadowRoot.prototype, 'activeElement'), SHADOW_HOST = getter(g.ShadowRoot.prototype, 'host'),
        COMPOSED = { __proto__: null, composed: true };
    // The state of each window's document: range (null when empty), backward, whether a selectionchange is queued, the
    // column the last move by lines or paragraphs kept (null, or its x and the selection it left), and the ends it was last
    // set with (a script may move the range itself, which these keep apart).  The Selections of a document share its state:
    // its own, and one of each shadow root a script asked for, which shows the selection as that tree sees it (scopes holds
    // the tree of each, and the shadow roots a point may be in to be seen from it: the root itself, none for the document).
    var states = new SAFE_WEAK_MAP(), scopes = new SAFE_WEAK_MAP();
    function state(sel) {
      var st = WEAK_MAP_GET(states, sel);
      if (!st) throw new TypeError('Illegal invocation');
      return st;
    }
    // The range a Selection shows: the boundary points of the anchor and of the focus (ends() of the range in the Selection's
    // tree).  A range in a shadow tree inside it is shown as the place of its host, twice (a node of that tree is never
    // given to a script that may not have it); null without a range, or for one that is not in the tree.
    function shown(sel, st, r) {
      var scope, p;
      if (!r) return null;
      scope = WEAK_MAP_GET(scopes, sel);
      // The root live() found: in the document's own tree, the usual case, nothing more is walked.
      if (st.root === scope.tree) return ends(r, st.backward);
      p = RETARGET_POINT(START_NODE(r), START_OFFSET(r), scope.allowed, false);
      return p && ROOT(p[0]) === scope.tree ? [p[0], p[1], p[0], p[1]] : null;
    }
    // Whether a node is in the document: in its own tree or in one of its shadow trees.
    function holdsNode(st, node) { return ROOT(node, COMPOSED) === st.doc; }
    // The element that has the focus in the tree a node of the document is in (a shadow tree's is its own, not the host
    // the document shows for it).
    function active(node) {
      var root = ROOT(node);
      return NODE_TYPE(root) === 11 ? SHADOW_ACTIVE(root) : root.activeElement;
    }
    // The range, or null; a range a script moved out of the document no longer counts.  Keeps the root of the tree it starts
    // in, for shown(), which is asked right after.
    function live(st) {
      if (!st.range) return st.range;
      st.root = ROOT(START_NODE(st.range));
      if (st.root !== st.doc && !holdsNode(st, st.root)) st.range = null;
      return st.range;
    }
    function changed(st) {
      if (st.queued) return;
      st.queued = true;
      SET_TIMEOUT(function () { st.queued = false; native.fire(st.doc, new SAFE_EVENT('selectionchange'), 'selectionchange'); }, 0);
    }
    // The editing host a boundary is in, or null.
    function hostOf(node) {
      var e = node && NODE_TYPE(node) === 1 ? node : node && PARENT_NODE(node);
      if (!e || NODE_TYPE(e) !== 1 || !isEditable(e)) return null;
      for (; e && NODE_TYPE(e) === 1; e = PARENT_NODE(e)) if (isEditingHost(e)) return e;
      return null;
    }
    // The anchor's and the focus's boundary points of a range.
    function ends(range, backward) {
      if (backward) return [END_NODE(range), END_OFFSET(range), START_NODE(range), START_OFFSET(range)];
      return [START_NODE(range), START_OFFSET(range), END_NODE(range), END_OFFSET(range)];
    }
    function sameEnds(a, b) { return a[0] === b[0] && a[1] === b[1] && a[2] === b[2] && a[3] === b[3]; }
    // Whether a selection is painted: a range of text, or a caret in the host that has the focus.
    function seen(st, r, backward) {
      var host;
      if (!r) return false;
      if (!COLLAPSED(r)) return true;
      host = hostOf(backward ? START_NODE(r) : END_NODE(r));
      return !!host && hostOf(active(host)) === host;
    }
    function set(st, range, backward) {
      var host, next, held, same, paint;
      // A selection set, even where it already is, closes the undo history's open entry of an editing host.
      if (UNDO) UNDO.moved();
      // A selection that changes forgets the column (one set where it already is does not).
      if (st.column && (!range || !sameEnds(st.column.ends, ends(range, !!backward)))) st.column = null;
      // A selection set where it already is (as it was last set, and as its range is now) changes nothing: no event, no paint.
      next = range ? ends(range, !!backward) : null;
      held = live(st);
      same = range ? !!held && !!st.at && sameEnds(st.at, next) && sameEnds(ends(held, st.backward), next) : !held;
      paint = !same && (seen(st, held, st.backward) || seen(st, range, !!backward));
      st.range = range;
      st.backward = !!backward;
      st.at = next;
      native.selectionChanged(range, st.backward, paint);
      if (!same) changed(st);
      host = range ? hostOf(backward ? START_NODE(range) : END_NODE(range)) : null;
      if (host && ELEMENT_FOCUS && active(host) !== host) ELEMENT_FOCUS(host);
    }
    // The text of the range as it is rendered (inner-text.js), or '' without one.
    function rendered(r) {
      if (!r || COLLAPSED(r)) return '';
      return SELECTION.rendered ? SELECTION.rendered(START_NODE(r), START_OFFSET(r), END_NODE(r), END_OFFSET(r), COMMON_ANCESTOR(r)) : RANGE_STRING(r);
    }
    // A new range collapsed at [node, offset]: setStart throws for a doctype or an offset past the node's length.
    function point(st, node, offset) {
      var r = CREATE_RANGE(st.doc);
      SET_START(r, node, offset);
      RANGE_COLLAPSE(r, true);
      return r;
    }
    // A new range from the anchor to the focus (in tree order) and whether the focus comes first; null if either is outside the
    // document, or the two are in different trees of it (a range has one tree).
    function between(st, an, ao, fn, fo) {
      var r = point(st, an, ao), f = point(st, fn, fo);
      if (!holdsNode(st, an) || ROOT(an) !== ROOT(fn)) return null;
      SET_END(r, fn, fo);
      if (START_NODE(r) === an && START_OFFSET(r) === ao) return [r, false];
      SET_END(f, an, ao);
      return [f, true];
    }
    function offset(v) { return v === undefined ? 0 : v >>> 0; }
    // A node of any window (the getter of Node refuses everything else).
    function isNode(v) { try { NODE_TYPE(v); } catch (e) { return false; } return true; }
    function isRange(v) { try { COMMON_ANCESTOR(v); } catch (e) { return false; } return true; }
    function Selection(token = undefined, tree, st) {
      var allowed = new SAFE_SET();
      if (token !== TOKEN) throw new TypeError('Illegal constructor');
      if (tree !== st.doc) SET_ADD(allowed, tree);
      WEAK_MAP_SET(states, this, st);
      WEAK_MAP_SET(scopes, this, { tree: tree, allowed: allowed });
    }
    tag(Selection, 'Selection');
    // An accessor of the range as the Selection shows it (a, of shown()), with its state and the range itself.
    function accessor(name, f) {
      REFLECT_DEFINE_PROPERTY(Selection.prototype, name, { __proto__: null, get: function () { var st = state(this), r = live(st); return f(shown(this, st, r), st, r); }, configurable: true, enumerable: true });
    }
    function anchorNode(a) { return a ? a[0] : null; }
    function anchorOffset(a) { return a ? a[1] : 0; }
    function focusNode(a) { return a ? a[2] : null; }
    function focusOffset(a) { return a ? a[3] : 0; }
    accessor('anchorNode', anchorNode);
    accessor('anchorOffset', anchorOffset);
    accessor('focusNode', focusNode);
    accessor('focusOffset', focusOffset);
    accessor('isCollapsed', function (a) { return !a || (a[0] === a[2] && a[1] === a[3]); });
    accessor('rangeCount', function (a) { return a ? 1 : 0; });
    // The type and the direction are those of the range itself, though it is shown collapsed at a host.
    accessor('type', function (a, st, r) { return !a ? 'None' : COLLAPSED(r) ? 'Caret' : 'Range'; });
    // The names older pages use for the anchor and the focus.
    accessor('baseNode', anchorNode);
    accessor('baseOffset', anchorOffset);
    accessor('extentNode', focusNode);
    accessor('extentOffset', focusOffset);
    accessor('direction', function (a, st, r) { return !a || COLLAPSED(r) ? 'none' : st.backward ? 'backward' : 'forward'; });
    // The range itself; one in a shadow tree inside the Selection's is not given away, but a new one, collapsed at its host.
    def(Selection.prototype, 'getRangeAt', function getRangeAt(index) {
      var st = state(this), r = live(st), a = shown(this, st, r);
      if (!a || (index >>> 0) !== 0) throw new SAFE_DOM_EXCEPTION("Failed to execute 'getRangeAt' on 'Selection': " + (index >>> 0) + ' is not a valid index.', 'IndexSizeError');
      return ROOT(START_NODE(r)) === WEAK_MAP_GET(scopes, this).tree ? r : point(st, a[0], a[1]);
    });
    def(Selection.prototype, 'addRange', function addRange(range) {
      var st = state(this);
      if (!isRange(range)) throw new TypeError("Failed to execute 'addRange' on 'Selection': parameter 1 is not of type 'Range'.");
      if (!holdsNode(st, START_NODE(range)) || live(st)) return;
      set(st, range, false);
    });
    function empty(sel) { var st = state(sel); if (live(st)) set(st, null, false); }
    def(Selection.prototype, 'removeAllRanges', function removeAllRanges() { empty(this); });
    def(Selection.prototype, 'empty', function empty_() { empty(this); });
    function collapse(sel, node, off) {
      var st = state(sel), r;
      if (node === null || node === undefined) { empty(sel); return; }
      r = point(st, node, offset(off));
      if (holdsNode(st, node)) set(st, r, false);
    }
    def(Selection.prototype, 'collapse', function collapse_(node, off = undefined) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'collapse' on 'Selection': 1 argument required, but only 0 present.");
      collapse(this, node, off);
    });
    def(Selection.prototype, 'setPosition', function setPosition(node, off = undefined) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'setPosition' on 'Selection': 1 argument required, but only 0 present.");
      collapse(this, node, off);
    });
    function toEdge(sel, start, name) {
      var st = state(sel), r = live(st);
      if (!r) throw new SAFE_DOM_EXCEPTION("Failed to execute '" + name + "' on 'Selection': there is no selection.", 'InvalidStateError');
      set(st, start ? point(st, START_NODE(r), START_OFFSET(r)) : point(st, END_NODE(r), END_OFFSET(r)), false);
    }
    def(Selection.prototype, 'collapseToStart', function collapseToStart() { toEdge(this, true, 'collapseToStart'); });
    def(Selection.prototype, 'collapseToEnd', function collapseToEnd() { toEdge(this, false, 'collapseToEnd'); });
    def(Selection.prototype, 'extend', function extend(node, off = undefined) {
      var st = state(this), r = live(st), an, ao, b;
      if (!holdsNode(st, node)) return;
      if (!r) throw new SAFE_DOM_EXCEPTION("Failed to execute 'extend' on 'Selection': The selection holds no range to extend.", 'InvalidStateError');
      an = st.backward ? END_NODE(r) : START_NODE(r);
      ao = st.backward ? END_OFFSET(r) : START_OFFSET(r);
      b = between(st, an, ao, node, offset(off));
      if (b) set(st, b[0], b[1]);
    });
    function nodeOrNull(v, which) {
      if (v === null || v === undefined) return null;
      if (!isNode(v)) throw new TypeError("Failed to execute 'setBaseAndExtent' on 'Selection': parameter " + which + " is not of type 'Node'.");
      return v;
    }
    def(Selection.prototype, 'setBaseAndExtent', function setBaseAndExtent(an, ao, fn, fo) {
      var st = state(this), b;
      if (arguments.length < 4) throw new TypeError("Failed to execute 'setBaseAndExtent' on 'Selection': 4 arguments required, but only " + arguments.length + " present.");
      // Every argument is converted, in order, before a missing node ends the call.
      an = nodeOrNull(an, 1);
      ao = offset(ao);
      fn = nodeOrNull(fn, 3);
      fo = offset(fo);
      if (an === null) { empty(this); return; }
      if (fn === null) { collapse(this, an, ao); return; }
      b = between(st, an, ao, fn, fo);
      if (b) set(st, b[0], b[1]);
    });
    def(Selection.prototype, 'selectAllChildren', function selectAllChildren(node) {
      var st = state(this), r = CREATE_RANGE(st.doc);
      SELECT_CONTENTS(r, node);
      if (holdsNode(st, node)) set(st, r, false);
    });
    // modify(alter, direction, granularity): moves the focus (and, to move, the anchor with it) by a unit of the drawn page
    // (selection-modify.js); a word it does not know, or an empty selection, leaves the selection as it is.
    var ALTERS = { __proto__: null, 'move': 1, 'extend': 1 };
    var DIRECTIONS = { __proto__: null, 'forward': 1, 'backward': 1, 'left': 1, 'right': 1 };
    var GRANULARITIES = { __proto__: null, 'character': 1, 'word': 1, 'sentence': 1, 'line': 1, 'paragraph': 1, 'lineboundary': 1, 'sentenceboundary': 1, 'paragraphboundary': 1, 'documentboundary': 1 };
    function keyword(v) { return v === undefined ? '' : STRING_TO_LOWER_CASE(`${v}`); }
    def(Selection.prototype, 'modify', function modify(alter = undefined, direction = undefined, granularity = undefined) {
      var st = state(this), r, a = keyword(alter), d = keyword(direction), unit = keyword(granularity);
      r = live(st);
      if (!ALTERS[a] || !DIRECTIONS[d] || !GRANULARITIES[unit] || !r || !SELECTION.modify) return;
      moveBy(this, st, r, a, d, unit);
    });
    // What modify() does with words it takes, for a selection that holds a range.  The keys of an editing host also move
    // by 'page', which modify() does not take.
    function moveBy(selection, st, r, a, d, unit) {
      var move, b, to, at, column = null;
      at = ends(r, st.backward);
      // The column is kept only while the selection is the one it was left with (a script may have moved the range itself).
      // A move by pages takes none, and leaves none: it starts from where the caret is, as Chromium does.
      if (unit !== 'page' && st.column && sameEnds(st.column.ends, at)) column = st.column.x;
      // A page move of a range goes from its end toward which it moves.
      if (unit === 'page' && a === 'move') at = d === 'forward' ? [at[0], at[1], END_NODE(r), END_OFFSET(r)] : [at[0], at[1], START_NODE(r), START_OFFSET(r)];
      to = SELECTION.modify(st.doc, at[0], at[1], at[2], at[3], d, unit, column);
      if (!to) return;
      move = a === 'move';
      // Moving a range by a character only collapses it to the end the move goes to.
      if (move && unit === 'character' && !COLLAPSED(r)) { toEdge(selection, !to.forward, 'modify'); return; }
      if (!to.focus) return;
      if (move) {
        set(st, point(st, to.focus[0], to.focus[1]), false);
      } else {
        b = between(st, to.anchor[0], to.anchor[1], to.focus[0], to.focus[1]);
        if (!b) return;
        set(st, b[0], b[1]);
      }
      if (unit === 'page') st.column = null;
      else if ((unit === 'line' || unit === 'paragraph') && st.range) st.column = { x: to.column, ends: ends(st.range, st.backward) };
    }
    // containsNode(node, allowPartialContainment): whether the selection holds all of the node (both of its places in its parent lie
    // within the range, or for character data both ends of its characters do), or with allowPartialContainment any of it.
    def(Selection.prototype, 'containsNode', function containsNode(node, allowPartialContainment = false) {
      var st = state(this), r = live(st), type, parent, n, index = 0;
      if (arguments.length < 1) throw new TypeError("Failed to execute 'containsNode' on 'Selection': 1 argument required, but only 0 present.");
      if (!isNode(node)) throw new TypeError("Failed to execute 'containsNode' on 'Selection': parameter 1 is not of type 'Node'.");
      if (!r || ROOT(node) !== ROOT(START_NODE(r))) return false;
      if (allowPartialContainment) return INTERSECTS(r, node);
      // Text, CDATA sections, processing instructions and comments: selected from their first character to their last.
      type = NODE_TYPE(node);
      if ((type === 3 || type === 4 || type === 7 || type === 8) && COMPARE_POINT(r, node, 0) >= 0 && COMPARE_POINT(r, node, DATA_LENGTH(node)) <= 0) return true;
      parent = PARENT_NODE(node);
      if (!parent) return false;
      for (n = PREVIOUS_SIBLING(node); n; n = PREVIOUS_SIBLING(n)) index++;
      return COMPARE_POINT(r, parent, index) >= 0 && COMPARE_POINT(r, parent, index + 1) <= 0;
    });
    // Empties the selection, for the very Range it holds.
    def(Selection.prototype, 'removeRange', function removeRange(range) {
      var st = state(this);
      if (!isRange(range)) throw new TypeError("Failed to execute 'removeRange' on 'Selection': parameter 1 is not of type 'Range'.");
      if (live(st) !== range) throw new SAFE_DOM_EXCEPTION("Failed to execute 'removeRange' on 'Selection': Range not found.", 'NotFoundError');
      set(st, null, false);
    });
    // Deletes what is selected; the range stays, collapsed where the contents were.
    def(Selection.prototype, 'deleteFromDocument', function deleteFromDocument() {
      var st = state(this), r = live(st), before;
      if (!r) return;
      before = ends(r, false);
      DELETE_CONTENTS(r);
      if (!sameEnds(before, ends(r, false))) changed(st);
    });
    def(Selection.prototype, 'toString', function toString() { return rendered(live(state(this))); });
    // getComposedRanges({shadowRoots}): the range as StaticRanges, its ends moved out of the shadow trees that are not among
    // those given (nor around them): the start before the host, the end after it.
    def(Selection.prototype, 'getComposedRanges', function getComposedRanges(options = undefined) {
      var st = state(this), r = live(st), a, b, allowed = ALLOWED_ROOTS(options, "Failed to execute 'getComposedRanges' on 'Selection': ", 'GetComposedRangesOptions');
      if (!r) return [];
      a = RETARGET_POINT(START_NODE(r), START_OFFSET(r), allowed, false);
      b = RETARGET_POINT(END_NODE(r), END_OFFSET(r), allowed, true);
      return a && b ? [EDITING.staticRange([a[0], a[1], b[0], b[1]])] : [];
    });
    def(g, 'Selection', Selection);
    var selections = new SAFE_WEAK_MAP();
    function selectionOf(doc) {
      var s;
      if (doc !== g.document) return null;
      s = WEAK_MAP_GET(selections, doc);
      if (!s) { s = new Selection(TOKEN, doc, { doc: doc, range: null, backward: false, queued: false, column: null, at: null, root: null }); WEAK_MAP_SET(selections, doc, s); }
      return s;
    }
    def(g, 'getSelection', function getSelection() { return selectionOf(g.document); });
    def(g.Document.prototype, 'getSelection', function getSelection() { return selectionOf(this); });
    // A shadow root's own Selection, one object for each root, shares the state of its document's.
    def(g.ShadowRoot.prototype, 'getSelection', function getSelection() {
      var s;
      SHADOW_HOST(this);
      s = WEAK_MAP_GET(selections, this);
      if (s) return s;
      s = selectionOf(OWNER(this));
      if (!s) return null;
      s = new Selection(TOKEN, this, state(s));
      WEAK_MAP_SET(selections, this, s);
      return s;
    });
    // What the engine asks of the window's selection: put the caret at a point (0, a null node empties it), give its text
    // (1), select with the pointer (2, selection-pointer.js), hear that an element gets the focus (3), or select from one
    // point to another (4: the start, its offset, the end, its offset).
    native.setSelectionHook(function (what, node, off, hit, how) {
      var s = selectionOf(g.document);
      if (!s) return '';
      if (what === 0) { collapse(s, node, off); return ''; }
      if (what === 3) { focused(node); return ''; }
      if (what === 4) { REFLECT_APPLY(BASE_AND_EXTENT, s, [node, off, hit, how]); return ''; }
      if (what === 2) return SELECTION.pointer ? SELECTION.pointer(node, off, hit, how) : 1;
      return rendered(live(state(s)));
    });
    SELECTION.range = function (doc) { var s = selectionOf(doc); return s ? live(state(s)) : null; };
    SELECTION.host = hostOf;
    SELECTION.same = sameEnds;
    // The anchor's and the focus's boundary points of the document's selection, or null.
    SELECTION.ends = function (doc) { var s = selectionOf(doc), st = s && state(s), r = st && live(st); return r ? ends(r, st.backward) : null; };
    // The ends of the document's selection in tree order, or null.
    SELECTION.points = function (doc) {
      var s = selectionOf(doc), r = s && live(state(s));
      return r ? [START_NODE(r), START_OFFSET(r), END_NODE(r), END_OFFSET(r)] : null;
    };
    SELECTION.put = function (doc, node, off) { var s = selectionOf(doc); if (s) collapse(s, node, off); };
    var BASE_AND_EXTENT = Selection.prototype.setBaseAndExtent;
    SELECTION.span = function (doc, an, ao, fn, fo) { var s = selectionOf(doc); if (s) REFLECT_APPLY(BASE_AND_EXTENT, s, [an, ao, fn, fo]); };
    SELECTION.move = function (doc, alter, direction, granularity) {
      var s = selectionOf(doc), st = s && state(s), r = st && live(st);
      if (r && SELECTION.modify) moveBy(s, st, r, alter, direction, granularity);
    };
    SELECTION.focus = function (doc) { var s = selectionOf(doc), st = s && state(s), r = st && live(st); return r ? ends(r, st.backward)[2] : null; };
    SELECTION.anchor = function (doc) { var s = selectionOf(doc), st = s && state(s), r = st && live(st), a = r && ends(r, st.backward); return a ? [a[0], a[1]] : null; };
    SELECTION.text = function (doc) { var s = selectionOf(doc), r = s && live(state(s)); return rendered(r); };
    // Selects everything: the editing host the selection is in, the shadow tree it is in, or the document.  A page may refuse
    // it: selectstart fires first, at the host edited or at the body, and for a shadow tree at its host.
    SELECTION.all = function (doc) {
      var s = selectionOf(doc), st, r, host, tree, target, body = doc.body || doc.documentElement;
      if (!s || !body) return;
      st = state(s);
      r = live(st);
      host = r ? hostOf(START_NODE(r)) : null;
      tree = r ? ROOT(START_NODE(r)) : doc;
      target = body = host || body;
      // A selection outside every editing host, in a shadow tree, takes that tree.
      if (NODE_TYPE(tree) === 11) {
        target = SHADOW_HOST(tree);
        body = host || tree;
      }
      if (!native.fire(target, new SAFE_EVENT('selectstart', { __proto__: null, bubbles: true, cancelable: true }), 'selectstart')) return;
      // The listeners may have taken out what was to be selected.
      if (!holdsNode(st, body)) return;
      r = CREATE_RANGE(doc);
      SELECT_CONTENTS(r, body);
      set(st, r, false);
    };
    // Focusing an editing host puts the caret at its start unless the selection is in it already.  The engine tells of the
    // element before it fires focus: a listener at the window would see only the host of a shadow tree, and none at all for
    // a focus that moves within one.
    function focused(host) {
      var s, st, r, n;
      if (!host || NODE_TYPE(host) !== 1 || !isEditingHost(host) || !(s = selectionOf(OWNER(host)))) return;
      st = state(s);
      r = live(st);
      if (r && hostOf(START_NODE(r)) === host) return;
      // A press with shift extends from where the selection started instead.
      if (native.pressExtends(host)) return;
      for (n = host; FIRST_CHILD(n) && NODE_TYPE(n) === 1; n = FIRST_CHILD(n));
      set(st, point(st, NODE_TYPE(n) === 3 ? n : host, 0), false);
    }
  })();
