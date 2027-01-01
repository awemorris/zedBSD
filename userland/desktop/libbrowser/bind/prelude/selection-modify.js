// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- What Selection.modify() (selection.js) moves a caret by: the drawn places of the page in document order (those of one editing region), and the lines, words, sentences and paragraphs made of them
  if (typeof g.Range === 'function' && typeof g.Node === 'function' && typeof g.ShadowRoot === 'function' && typeof g.getComputedStyle === 'function') (function () {
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var N = g.Node.prototype, STRING_LAST_INDEX_OF = UNCURRY(String.prototype.lastIndexOf);
    var KIND = getter(N, 'nodeType'), PARENT = getter(N, 'parentNode'), FIRST = getter(N, 'firstChild'), LAST = getter(N, 'lastChild'),
        NEXT = getter(N, 'nextSibling'), PREVIOUS = getter(N, 'previousSibling');
    var ROOT = UNCURRY(N.getRootNode), HOST = getter(g.ShadowRoot.prototype, 'host');
    var DATA = getter(g.CharacterData.prototype, 'data'), NAME = getter(g.Element.prototype, 'localName');
    var STYLE = g.getComputedStyle, ABS = Math.abs;
    var SCROLL_HEIGHT = getter(g.Element.prototype, 'scrollHeight'), CLIENT_HEIGHT = getter(g.Element.prototype, 'clientHeight');
    // The displays whose boxes start and end a paragraph.
    var BLOCKS = { __proto__: null, 'block': 1, 'flex': 1, 'grid': 1, 'list-item': 1, 'table': 1, 'table-caption': 1, 'table-cell': 1, 'table-row': 1, 'flow-root': 1, '-webkit-box': 1 };
    // The elements whose contents have no caret places.
    var CLOSED = { __proto__: null, 'script': 1, 'style': 1, 'noscript': 1, 'template': 1, 'select': 1, 'textarea': 1, 'input': 1, 'progress': 1, 'meter': 1, 'canvas': 1, 'video': 1, 'audio': 1, 'iframe': 1 };
    // The elements that stand in a line as one thing: in an editing host a caret goes before and after them.
    var THINGS = { __proto__: null, 'img': 1, 'input': 1, 'textarea': 1, 'select': 1, 'video': 1, 'audio': 1, 'canvas': 1, 'iframe': 1, 'svg': 1, 'progress': 1, 'meter': 1 };
    // A character with what joins it: marks, joiners, variation selectors, skin tones and tags.
    var CLUSTER = /\r\n|[^](?:[\p{M}\u200C\uFE00-\uFE0F\u{1F3FB}-\u{1F3FF}\u{E0020}-\u{E007F}\u{E0100}-\u{E01EF}]|\u200D[^])*/gu;
    // A word: a line break; a run of Han, of hiragana or of katakana; other letters and digits (a soft hyphen and the
    // joiners among them, an apostrophe between letters, a dot or a comma between digits); a thing in the line; or a run
    // of other marks.
    var WORD = /\n|\uFFFC|(?:[\p{Script=Han}\u3006]\p{M}*)+|(?:\p{Script=Hiragana}\p{M}*)+|(?:[\p{Script=Katakana}\u30FC\uFF70\uFF9E\uFF9F]\p{M}*)+|(?:(?![\p{Script=Han}\u3006\p{Script=Hiragana}\p{Script=Katakana}\u30FC\uFF70\uFF9E\uFF9F])(?:[\p{L}\p{N}\p{M}_\u00AD\u200C\u200D]|(?<=\p{L})['\u2019](?=\p{L})|(?<=\p{N})[.,'](?=\p{N})))+|[^\s\p{L}\p{N}_\uFFFC]+/gu;
    // What a word of letters and digits starts with (else it is a run of other marks), and white space.
    var LETTERS = /^[\p{L}\p{N}\p{M}_\u00AD]/u, WHITE = /\s/;
    // Text that has white space after or before a character that is not (a point has passed a word there), a character that
    // is not white space, and one that joins what is before it (a mark, a joiner or the second half of a pair).
    var WORD_THEN_WHITE = /\S\s/, WHITE_THEN_WORD = /\s\S/, NOT_WHITE = /\S/, JOINED = /[\p{M}\u200C\u200D\uDC00-\uDFFF]/u;
    // What may end a sentence: its stop, what closes after it, and the white space; or a line break.
    var STOP = /[.!?。！？]+["'”’)\]]*\s*|\n/g;
    // What tells that it does not (Unicode's sentence boundaries): the sentence goes on with a comma and the like or another
    // stop; and after a period with a digit, with a capital right after a letter (U.S), or with a lower-case word.
    var GOES_ON = /^[,;:\-–—、，：；.!?。！？]/, PERIOD = /\.$/, CLOSED_PERIOD = /\.["'”’)\]]*\s*$/;
    var DIGIT = /^\p{Nd}/u, CAPITAL = /^\p{Lu}/u, CASED = /[\p{Lu}\p{Ll}]$/u, LOWER_WORD = /^[^\p{L}\n.!?。！？]*\p{Ll}/u;
    var SPACE = /^[ \t\n\r\f]$/, BLANK = /^[ \t\n\r\f]*$/, BREAKS = /[\r\n]/g, KEPT = /^pre|^break/;
    var RTL = /[\u0590-\u08FF\uFB1D-\uFDFF\uFE70-\uFEFF]/, LETTER = /\p{L}/u;

    // The region of a view that reaches the leaves of every region.
    var ANY = {};
    // What one call of modify() reads of the document: its root (the shadow root the selection is in, which a move does
    // not leave), the editing region the move stays in and the regions, styles and character boundaries it has asked for.
    function view(doc, node) {
      var tree = ROOT(node), v = { __proto__: null, root: KIND(tree) === 11 ? tree : doc.body || doc.documentElement, region: null, regions: new SAFE_MAP(), styles: new SAFE_MAP(), clusters: new SAFE_MAP(), things: false };
      v.region = regionOf(v, KIND(node) === 1 ? node : PARENT(node));
      return v;
    }
    // The same view reaching every region.
    function whole(v) {
      return { __proto__: null, root: v.root, region: ANY, regions: v.regions, styles: v.styles, clusters: v.clusters };
    }
    // The editing region an element's content is in: its editing host when it is editable; the outermost element that is
    // not editable within a host, for what a host holds that is not; else null, the content outside every host.
    function regionOf(v, element) {
      var region, e, top;
      if (!element || KIND(element) !== 1) return null;
      region = MAP_GET(v.regions, element);
      if (region !== undefined) return region;
      region = null;
      if (isEditable(element)) {
        for (e = element; e && KIND(e) === 1; e = PARENT(e)) if (isEditingHost(e)) { region = e; break; }
      } else {
        for (top = element, e = PARENT(element); e && KIND(e) === 1; top = e, e = PARENT(e)) if (isEditable(e)) { region = top; break; }
      }
      MAP_SET(v.regions, element, region);
      return region;
    }
    // The element whose style a shadow root's own content takes: its host.
    function styled(element) { return element && KIND(element) === 11 ? HOST(element) : element; }
    function styleOf(v, element) {
      element = styled(element);
      var s = MAP_GET(v.styles, element);
      if (s === undefined) { s = REFLECT_APPLY(STYLE, g, [element]); MAP_SET(v.styles, element, s); }
      return s;
    }
    // Whether an element's subtree has caret places: it is drawn and is not a control or a script.
    function open(v, node) {
      return KIND(node) === 1 && CLOSED[NAME(node)] !== 1 && styleOf(v, node).display !== 'none';
    }
    function isBreak(v, node) {
      return KIND(node) === 1 && NAME(node) === 'br' && styleOf(v, node).display !== 'none';
    }
    // Whether a node is a thing that stands in a line of the editing host a move stays in, and is drawn: a picture, a field,
    // or an element that is not edited.  A caret goes before and after it, and not into it.
    function isThing(v, node) {
      var parent = PARENT(node), s, r;
      if (!v.things || !parent || regionOf(v, parent) !== v.region) return false;
      if (THINGS[NAME(node)] !== 1 && isEditable(node)) return false;
      s = styleOf(v, node);
      if (s.display === 'none' || BLOCKS[s.display] === 1 || s.float !== 'none' || s.position === 'absolute' || s.position === 'fixed') return false;
      r = native.caretRect ? native.caretRect(parent, indexOf(node)) : null;
      return !!r && (r[2] > 0 || r[3] > 0);
    }
    // Whether a node has caret places of its own: a line break, a thing in the line, or a visible text that is drawn.
    function isLeaf(v, node) {
      var kind = KIND(node), parent, data, list, i;
      if (kind === 1) return isBreak(v, node) || isThing(v, node);
      if (kind !== 3 && kind !== 4) return false;
      data = DATA(node);
      parent = styled(PARENT(node));
      if (data.length === 0 || !parent || KIND(parent) !== 1 || styleOf(v, parent).visibility !== 'visible') return false;
      if (v.loose || !REGEXP_TEST(BLANK, data)) return true;
      // White space alone may have collapsed to nothing.
      list = native.textRects ? native.textRects(node, 0, data.length) : null;
      // (Collapsed white space has no width in a horizontal line and no height in a vertical one.)
      for (i = 0; list && i + 3 < list.length; i += 4) if (list[i + 2] > 0 && list[i + 3] > 0) return true;
      return false;
    }
    // The node after or before one in document order within the root, not entering what has no places.
    function following(v, node) {
      if (open(v, node) && FIRST(node)) return FIRST(node);
      for (; node && node !== v.root; node = PARENT(node)) if (NEXT(node)) return NEXT(node);
      return null;
    }
    function preceding(v, node) {
      if (node === v.root) return null;
      if (!PREVIOUS(node)) return PARENT(node) === v.root ? null : PARENT(node);
      node = PREVIOUS(node);
      while (open(v, node) && LAST(node)) node = LAST(node);
      return node;
    }
    // Whether a node has places the move may go to: a drawn leaf of the editing region it stays in.
    function reached(v, node) {
      return isLeaf(v, node) && shown(v, node) && (v.region === ANY || regionOf(v, PARENT(node)) === v.region);
    }
    function nextLeaf(v, node) {
      for (node = following(v, node); node; node = following(v, node)) if (reached(v, node)) return node;
      return null;
    }
    function previousLeaf(v, node) {
      for (node = preceding(v, node); node; node = preceding(v, node)) if (reached(v, node)) return node;
      return null;
    }
    // Whether no ancestor keeps a node from being drawn.
    function shown(v, node) {
      for (node = PARENT(node); node && node !== v.root; node = PARENT(node)) if (!open(v, node)) return false;
      return true;
    }
    function isText(node) { return KIND(node) !== 1; }
    // Whether a leaf is a line break (else it is a text or a thing).
    function endsLine(leaf) { return !isText(leaf) && NAME(leaf) === 'br'; }
    // The last offset of a leaf: a thing has 0 before it and 1 after it.
    function size(node) { return isText(node) ? DATA(node).length : endsLine(node) ? 0 : 1; }
    function indexOf(node) {
      var index = 0;
      for (node = PREVIOUS(node); node; node = PREVIOUS(node)) index++;
      return index;
    }
    // The paragraph a leaf is in: its nearest ancestor with a block's box.
    function blockOf(v, node) {
      for (node = PARENT(node); node && node !== v.root; node = PARENT(node)) if (BLOCKS[styleOf(v, node).display] === 1) return node;
      return v.root;
    }
    // A place is {n: leaf, o: offset} (a line break has the offset 0, the place before it); the boundary point of one:
    function boundary(p) { return isText(p.n) ? [p.n, p.o] : [PARENT(p.n), indexOf(p.n) + p.o]; }
    // (r is the caret's rectangle there once rectOf has asked for it.)
    function place(node, offset) { return { n: node, o: offset, r: undefined }; }
    function startOf(node) { return place(node, 0); }
    function endOf(node) { return place(node, size(node)); }
    // The place a boundary point stands for, or null when the root has none.
    function placeOf(v, node, offset) {
      var child, i, found, last, back;
      if (KIND(node) !== 1 && KIND(node) !== 9 && KIND(node) !== 11) {
        if (reached(v, node)) return place(node, offset);
        found = nextLeaf(v, node);
        if (found) return startOf(found);
        found = previousLeaf(v, node);
        return found ? endOf(found) : null;
      }
      child = FIRST(node);
      for (i = 0; child && i < offset; i++) child = NEXT(child);
      if (child) {
        if (reached(v, child)) return startOf(child);
        found = nextLeaf(v, child);
        // After a thing that ends a line, the place is there and not at the start of the paragraph after it.
        if (v.things && !(found && blockOf(v, found) === blockOf(v, child))) {
          back = previousLeaf(v, child);
          if (back && !isText(back) && !endsLine(back) && blockOf(v, back) === blockOf(v, child)) return endOf(back);
        }
        if (found) return startOf(found);
      }
      // Past the last child: the end of the last leaf inside the node or before it.
      last = node;
      while (LAST(last) && (last === node || open(v, last))) last = LAST(last);
      if (last !== node && reached(v, last)) return endOf(last);
      found = previousLeaf(v, last);
      return found ? endOf(found) : null;
    }
    // The offsets of a text's characters, each with what joins it.
    function clusters(v, node) {
      var list = MAP_GET(v.clusters, node), data, m;
      if (list) return list;
      data = DATA(node);
      list = [0];
      CLUSTER.lastIndex = 0;
      while ((m = REGEXP_EXEC(CLUSTER, data)) !== null) list[list.length] = CLUSTER.lastIndex;
      MAP_SET(v.clusters, node, list);
      return list;
    }
    // The next or previous offset or leaf, whether or not it draws the caret elsewhere.
    function neighbor(v, p, forward) {
      var list, low, high, middle, leaf;
      if (!isText(p.n) && (forward ? p.o < size(p.n) : p.o > 0)) return place(p.n, forward ? 1 : 0);
      if (isText(p.n) && (forward ? p.o < size(p.n) : p.o > 0)) {
        // The first offset after the place, or the last one before it, of the offsets in order (0 and the text's length among them).
        list = clusters(v, p.n);
        low = 0;
        high = list.length - 1;
        while (low < high) {
          middle = low + high + (forward ? 0 : 1) >> 1;
          if (forward) {
            if (list[middle] > p.o) high = middle; else low = middle + 1;
          } else if (list[middle] < p.o) low = middle; else high = middle - 1;
        }
        return place(p.n, list[low]);
      }
      leaf = forward ? nextLeaf(v, p.n) : previousLeaf(v, p.n);
      if (!leaf) return null;
      return forward ? startOf(leaf) : endOf(leaf);
    }
    // A vertical line's caret (one with a width) as [along its line, across the lines, its thickness, sign], so that the along
    // coordinate runs the way of the line and the across one grows toward the next line, as x and y do in horizontal text;
    // sign is that of the along coordinate to the viewport's y.
    function turned(v, p, r) {
      var mode = styleOf(v, PARENT(p.n)).writingMode;
      if (mode === 'sideways-lr') return [-r[1], r[0], r[3], -1];
      if (mode === 'vertical-lr') return [r[1], r[0], r[3], 1];
      return [r[1], -(r[0] + r[3]), r[3], 1];
    }
    // The caret's [x, y, height, 0] at a place (turned in a vertical line), or null; kept with the place, as the layout walks
    // the paragraph's lines for each and does not change while a move is found.
    function rectOf(v, p) {
      var b, r;
      if (p.r === undefined) {
        b = boundary(p);
        r = native.caretRect ? native.caretRect(b[0], b[1]) : null;
        p.r = r && r[3] > 0 ? turned(v, p, r) : r;
      }
      return p.r;
    }
    // Two caret rectangles on one line share more than half the shorter one's thickness (across the line).
    function sameLine(a, b) {
      var top = a[1] > b[1] ? a[1] : b[1], x = a[1] + a[2], y = b[1] + b[2];
      return (x < y ? x : y) - top > (a[2] < b[2] ? a[2] : b[2]) / 2;
    }
    function samePlace(a, b) { return ABS(a[0] - b[0]) < 0.5 && sameLine(a, b); }
    // The next place the caret is drawn elsewhere (collapsed white space is passed; a paragraph's edge is one step), or null.
    function step(v, p, forward) {
      var from = rectOf(v, p), block = blockOf(v, p.n), n = p, r, m;
      for (;;) {
        n = neighbor(v, n, forward);
        if (!n) return null;
        if (blockOf(v, n.n) !== block) {
          // The first drawn place of the paragraph entered.
          r = rectOf(v, n);
          for (;;) {
            m = neighbor(v, n, forward);
            if (!r || !m || m.n !== n.n || !rectOf(v, m) || !samePlace(r, rectOf(v, m))) return n;
            n = m;
          }
        }
        r = rectOf(v, n);
        if (r && !(from && samePlace(from, r))) return n;
      }
    }
    // A move back ends at the furthest back of the places drawn there: the end of the text before rather than the next one's
    // start.  Where nothing is drawn before them in the paragraph (white space it starts with), the place given stays.
    function upstream(v, p) {
      var block = blockOf(v, p.n), r = rectOf(v, p), u = p, m, other;
      if (!r) return p;
      for (;;) {
        m = neighbor(v, u, false);
        if (!m || blockOf(v, m.n) !== block) return p;
        other = rectOf(v, m);
        if (!other || !samePlace(r, other)) return u;
        u = m;
      }
    }
    // The leaves of a block around a node, their text joined, and where each leaf starts in it.  Cut into lines, it ends
    // at a line break too (the break is the last of the line it ends), as a paragraph does.
    function run(v, node, cut) {
      var block = blockOf(v, node), first = node, leaf, leaves = nodeArray(), starts = [], text = '';
      while ((leaf = previousLeaf(v, first)) && blockOf(v, leaf) === block && !(cut && endsLine(leaf))) first = leaf;
      for (leaf = first; leaf && blockOf(v, leaf) === block; leaf = nextLeaf(v, leaf)) {
        leaves[leaves.length] = leaf;
        starts[starts.length] = text.length;
        if (!isText(leaf)) text += endsLine(leaf) ? '\n' : '\uFFFC';
        else if (!collapses(v, leaf)) text += DATA(leaf);
        else text += substitute(BREAKS, DATA(leaf), blank);
        if (cut && endsLine(leaf)) break;
      }
      return { leaves: leaves, starts: starts, text: text };
    }
    function indexIn(r, p) {
      var i;
      for (i = 0; i < r.leaves.length; i++) if (r.leaves[i] === p.n) return r.starts[i] + p.o;
      return 0;
    }
    function leafAt(r, index) {
      var i = r.leaves.length - 1;
      while (i > 0 && r.starts[i] > index) i--;
      return i;
    }
    // The place before the character at an index of a paragraph's text (before a line break: the end of the text it ends).
    function before(r, index) {
      var i = leafAt(r, index), leaf = r.leaves[i];
      if (!endsLine(leaf)) return place(leaf, index - r.starts[i]);
      return i > 0 && isText(r.leaves[i - 1]) ? endOf(r.leaves[i - 1]) : startOf(leaf);
    }
    // The place after the character at an index (after a line break: the start of the next leaf).
    function after(r, index) {
      var i = leafAt(r, index), leaf = r.leaves[i];
      if (!endsLine(leaf)) return place(leaf, index - r.starts[i] + 1);
      return i + 1 < r.leaves.length ? startOf(r.leaves[i + 1]) : startOf(leaf);
    }
    // Whether the white space of a leaf collapses (its line breaks are then spaces).
    function collapses(v, leaf) {
      return !REGEXP_TEST(KEPT, styleOf(v, PARENT(leaf)).whiteSpace);
    }
    // The first and the last drawn places of a paragraph.
    function runStart(v, r) {
      var i = 0;
      if (collapses(v, r.leaves[0])) while (i < r.text.length && REGEXP_TEST(SPACE, r.text[i])) i++;
      return i < r.text.length ? before(r, i) : startOf(r.leaves[0]);
    }
    function runEnd(v, r) {
      var i = r.text.length;
      if (collapses(v, r.leaves[r.leaves.length - 1])) while (i > 0 && REGEXP_TEST(SPACE, r.text[i - 1])) i--;
      return i > 0 ? after(r, i - 1) : endOf(r.leaves[r.leaves.length - 1]);
    }
    function nextRun(v, r, forward) {
      var leaf = forward ? nextLeaf(v, r.leaves[r.leaves.length - 1]) : previousLeaf(v, r.leaves[0]);
      return leaf ? run(v, leaf) : null;
    }
    // The end of the next word, or the start of the previous one; a paragraph's edge is a line break, a word of its own.
    function word(v, p, forward) {
      var r = run(v, p.n), index = indexIn(r, p), m, start = -1;
      WORD.lastIndex = 0;
      while ((m = REGEXP_EXEC(WORD, r.text)) !== null) {
        // A line break that ends the block is the block's edge, not a word of the block.
        if (forward && WORD.lastIndex > index && !(m[0] === '\n' && WORD.lastIndex === r.text.length)) return after(r, WORD.lastIndex - 1);
        if (!forward && m.index < index) start = m.index;
      }
      if (start >= 0) return before(r, start);
      r = nextRun(v, r, forward);
      if (!r) return null;
      return forward ? runStart(v, r) : runEnd(v, r);
    }
    // Whether the stop found at a place of a paragraph's text ends a sentence.
    function ending(text, at, found) {
      var rest = STRING_SLICE(text, at + found.length);
      if (STRING_INDEX_OF(found, '\n') >= 0) return true;
      if (REGEXP_TEST(GOES_ON, rest)) return false;
      if (REGEXP_TEST(PERIOD, found) && (REGEXP_TEST(DIGIT, rest) ||
          (REGEXP_TEST(CAPITAL, rest) && REGEXP_TEST(CASED, STRING_SLICE(text, at < 2 ? 0 : at - 2, at))))) return false;
      return !(REGEXP_TEST(CLOSED_PERIOD, found) && REGEXP_TEST(LOWER_WORD, rest));
    }
    // Where the sentences of a paragraph start.
    function stops(text) {
      var out = [0], m;
      STOP.lastIndex = 0;
      while ((m = REGEXP_EXEC(STOP, text)) !== null) if (STOP.lastIndex < text.length && ending(text, m.index, m[0])) out[out.length] = STOP.lastIndex;
      return out;
    }
    // The next or previous start of a sentence; bounded to the paragraph for the sentence's own edge.
    function sentence(v, p, forward, bounded) {
      var r = run(v, p.n), index = indexIn(r, p), list, i, end;
      for (; r; r = nextRun(v, r, forward), index = forward ? -1 : Infinity) {
        // The next paragraph's first sentence starts where its text does.
        if (index === -1) return runStart(v, r);
        list = stops(r.text);
        if (forward) {
          for (i = 0; i < list.length; i++) if (list[i] > index) return before(r, list[i]);
          end = runEnd(v, r);
          if (bounded || index < indexIn(r, end)) return end;
        } else {
          for (i = list.length - 1; i >= 0; i--) if (list[i] < index) return before(r, list[i]);
          if (bounded) return runStart(v, r);
        }
      }
      return null;
    }
    function documentEdge(v, p, forward) {
      var r = run(v, p.n), next;
      while ((next = nextRun(v, r, forward))) r = next;
      return forward ? runEnd(v, r) : runStart(v, r);
    }
    // The start or the end of the paragraph.  From outside every editing host it stops before an editable box in it.
    function paragraphEdge(v, p, forward) {
      var all = whole(v), block = blockOf(v, p.n), leaf = p.n, next, r, i, at;
      while (v.region === null) {
        next = forward ? nextLeaf(all, leaf) : previousLeaf(all, leaf);
        if (!next || blockOf(v, next) !== block || !isText(forward ? leaf : next)) break;
        if (regionOf(v, PARENT(next)) !== null) return forward ? endOf(leaf) : startOf(leaf);
        leaf = next;
      }
      r = run(v, p.n, true);
      i = indexIn(r, p);
      // A line break the text keeps (pre's) ends the paragraph before it and starts the next one after it.
      if (forward) {
        at = STRING_INDEX_OF(r.text, '\n', i);
        return at >= 0 && isText(r.leaves[leafAt(r, at)]) ? before(r, at) : runEnd(v, r);
      }
      for (at = i - 1; at >= 0 && r.text[at] !== '\n'; at--);
      return at >= 0 ? before(r, at + 1) : runStart(v, r);
    }
    // A span grown so that it takes no part of an element of user-select all: a start inside one goes to its start and an end
    // inside one to its end.  A point at the edge of one is outside it.
    SELECTION.atomic = function (doc, s) {
      var v = view(doc, s[0]), from = atomOf(v, s[0], s[1]), to = atomOf(v, s[2], s[3]);
      return [from ? from[0] : s[0], from ? from[1] : s[1], to ? to[2] : s[2], to ? to[3] : s[3]];
    };
    // The boundary points of the element of user-select all a point is inside, or null.
    function atomOf(v, node, offset) {
      var top = allAround(v, node), p, a, b;
      if (!top) return null;
      p = placeOf(v, node, offset);
      a = placeOf(v, top, 0);
      b = placeOf(v, top, Infinity);
      if (!p || !a || !b || !within(top, a.n) || !within(top, b.n)) return null;
      if ((p.n === a.n && p.o === a.o) || (p.n === b.n && p.o === b.o)) return null;
      return between(a, b);
    }
    // The outermost element around a node whose user-select is all (outside the editing hosts), or null.
    function allAround(v, node) {
      var e = KIND(node) === 1 ? node : PARENT(node), top = null;
      for (; e && KIND(e) === 1 && !isEditable(e) && styleOf(v, e).userSelect === 'all'; e = PARENT(e)) top = e;
      return top;
    }
    function within(top, node) {
      for (; node; node = PARENT(node)) if (node === top) return true;
      return false;
    }
    // The boundary points of two places: [start node, offset, end node, offset].
    function between(a, b) {
      var x = boundary(a), y = boundary(b);
      return [x[0], x[1], y[0], y[1]];
    }
    // The view the units of a press are found in: it takes white space alone as drawn without asking the layout, which
    // costs a walk of the paragraph's lines for each, and reaches every region from outside the editing hosts.
    function loose(v) {
      return { __proto__: null, root: v.root, region: v.region === null ? ANY : v.region, regions: v.regions, styles: v.styles, clusters: v.clusters, loose: true };
    }
    // The button a node is in, within its paragraph, or null.
    function buttonOf(node, block) {
      for (node = PARENT(node); node && node !== block; node = PARENT(node)) if (NAME(node) === 'button') return node;
      return null;
    }
    // The drawn elements a word does not go across, though they stand in its line.
    var WORD_STOPS = { __proto__: null, 'audio': 1, 'iframe': 1, 'img': 1, 'input': 1, 'meter': 1, 'object': 1, 'progress': 1, 'select': 1, 'textarea': 1 };
    // Whether an element divides the text around it into paragraphs though it may hold none: a drawn block in the flow.
    function divides(v, node) {
      var s = styleOf(v, node);
      return BLOCKS[s.display] === 1 && s.float === 'none' && s.position !== 'absolute' && s.position !== 'fixed' && shown(v, node);
    }
    // The next text of a paragraph from a leaf in a direction (all is loose(v)): null at the paragraph's edge (no leaf, a
    // block's edge, a block without text or a br), false where the text stops without it (before an editable box from
    // outside every editing host, and for a word, narrow, at a drawn image, field or frame or at a button's edge).
    function beyond(v, all, leaf, block, forward, narrow) {
      var n = forward ? following(all, leaf) : preceding(all, leaf);
      while (n && !reached(all, n)) {
        if (KIND(n) === 1) {
          if (divides(v, n)) return null;
          if (narrow && WORD_STOPS[NAME(n)] === 1 && styleOf(v, n).display !== 'none' && shown(v, n)) return false;
        }
        n = forward ? following(all, n) : preceding(all, n);
      }
      if (!n || !isText(n) || blockOf(v, n) !== block) return null;
      if (v.region === null && regionOf(v, PARENT(n)) !== null) return false;
      if (narrow && buttonOf(n, block) !== buttonOf(leaf, block)) return false;
      return n;
    }
    // A text leaf's characters, its collapsed line breaks as spaces.
    function textOf(v, leaf) { return collapses(v, leaf) ? substitute(BREAKS, DATA(leaf), blank) : DATA(leaf); }
    // The text of a place's paragraph on one side of it: {leaves, edge}, the leaves beyond the place's own in the order met
    // ([leaf, text]) and where the text stops, [leaf, offset], or null at the paragraph's edge.  It stops at the nearest
    // line break the text keeps, and for a word, narrow, once it is past a whole word and the white space after it.
    function sideOf(v, all, p, block, forward, narrow) {
      var leaves = nodeArray(), edge = null, seen = false, leaf = p.n, last = p.n, text, part, at;
      while (leaf) {
        text = textOf(v, leaf);
        // The part seen from the place: the place's own leaf is cut at it.
        part = leaf !== p.n ? text : forward ? STRING_SLICE(text, p.o) : STRING_SLICE(text, 0, p.o);
        if (leaf !== p.n) leaves[leaves.length] = [leaf, text];
        at = collapses(v, leaf) ? -1 : forward ? STRING_INDEX_OF(part, '\n') : STRING_LAST_INDEX_OF(part, '\n');
        if (at >= 0) {
          edge = [leaf, forward ? at + (leaf === p.n ? p.o : 0) : at + 1];
          break;
        }
        if (narrow) {
          if (REGEXP_TEST(forward ? WORD_THEN_WHITE : WHITE_THEN_WORD, part) || (seen && REGEXP_TEST(WHITE, part))) {
            edge = [leaf, forward ? text.length : 0];
            break;
          }
          seen = seen || REGEXP_TEST(NOT_WHITE, part);
        }
        last = leaf;
        leaf = beyond(v, all, leaf, block, forward, narrow);
      }
      // Stopped within the paragraph: the text ends at the last leaf's end, its white space kept.
      if (leaf === false) edge = [last, forward ? size(last) : 0];
      return { leaves: leaves, edge: edge };
    }
    // The text of a paragraph around a place, {leaves, starts, text, lo, hi, index}: the leaves and where each starts in the
    // text, what a unit may take of it (lo to hi) and where the place is; null without any.  narrow takes only what the word
    // at the place needs, so that a press in a long paragraph does not walk all of it.
    function around(v, p, narrow) {
      var all = loose(v), block = blockOf(v, p.n), back, ahead, leaf, i, lo, hi, index = 0;
      var leaves = nodeArray(), starts = [], text = '';
      // A line break's place is the end of the text before it.
      if (!isText(p.n)) {
        leaf = beyond(v, all, p.n, block, false, narrow);
        if (!leaf) return null;
        p = endOf(leaf);
      }
      back = sideOf(v, all, p, block, false, narrow);
      ahead = sideOf(v, all, p, block, true, narrow);
      function add(leaf, part) {
        if (back.edge && back.edge[0] === leaf) lo = text.length + back.edge[1];
        if (ahead.edge && ahead.edge[0] === leaf) hi = text.length + ahead.edge[1];
        if (leaf === p.n) index = text.length + p.o;
        leaves[leaves.length] = leaf;
        starts[starts.length] = text.length;
        text += part;
      }
      for (i = back.leaves.length - 1; i >= 0; i--) add(back.leaves[i][0], back.leaves[i][1]);
      add(p.n, textOf(v, p.n));
      for (i = 0; i < ahead.leaves.length; i++) add(ahead.leaves[i][0], ahead.leaves[i][1]);
      // At the paragraph's own edges, the collapsed white space is left out.
      if (lo === undefined) for (lo = 0; collapses(v, leaves[0]) && lo < text.length && REGEXP_TEST(SPACE, text[lo]); lo++);
      if (hi === undefined) for (hi = text.length; collapses(v, leaves[leaves.length - 1]) && hi > lo && REGEXP_TEST(SPACE, text[hi - 1]); hi--);
      return hi > lo ? { leaves: leaves, starts: starts, text: text, lo: lo, hi: hi, index: index } : null;
    }
    // The word at an index of a paragraph's text from lo to hi: the white space there, one of a run of other marks, or the word.
    function wordAt(r, index, lo, hi) {
      var start = index, end = index + 1, m, c, back, from;
      if (REGEXP_TEST(WHITE, r.text[index])) {
        while (start > lo && REGEXP_TEST(WHITE, r.text[start - 1])) start--;
        while (end < hi && REGEXP_TEST(WHITE, r.text[end])) end++;
        return between(before(r, start), after(r, end - 1));
      }
      // The words are cut from a little before the index, and from further back while the word found may have begun earlier.
      for (back = 256; ; back *= 2) {
        from = index - back > lo ? index - back : lo;
        while (from > lo && REGEXP_TEST(JOINED, r.text[from])) from--;
        WORD.lastIndex = from;
        while ((m = REGEXP_EXEC(WORD, r.text)) !== null && WORD.lastIndex <= index);
        if (!m) return null;
        if (m.index > from || from === lo) break;
      }
      start = m.index;
      end = WORD.lastIndex;
      if (!REGEXP_TEST(LETTERS, m[0])) {
        CLUSTER.lastIndex = start;
        while ((c = REGEXP_EXEC(CLUSTER, r.text)) !== null && CLUSTER.lastIndex <= index);
        start = c.index;
        end = CLUSTER.lastIndex;
      }
      return between(before(r, start), after(r, (end > hi ? hi : end) - 1));
    }
    // A word or a sentence.  From outside every editing host it is found over all the page, and the focus stays where it
    // is (null) when it would end inside an editable box.
    function unit(v, p, forward, granularity) {
      var seen = v.region === null ? whole(v) : v, to;
      if (granularity === 'word') to = word(seen, p, forward);
      else to = sentence(seen, p, forward, granularity === 'sentenceboundary');
      return to && v.region === null && regionOf(v, PARENT(to.n)) !== null ? null : to;
    }
    function lineEdge(v, p, forward) {
      var from = rectOf(v, p), n, r;
      if (!from) return null;
      while ((n = step(v, p, forward))) {
        r = rectOf(v, n);
        if (!r || !sameLine(from, r)) break;
        p = n;
      }
      return p;
    }
    // The place nearest x of the line a place is on, going on in the direction from it.
    function nearest(v, p, forward, x) {
      var line = rectOf(v, p), best = p, distance = ABS(line[0] - x), r;
      while ((p = step(v, p, forward))) {
        r = rectOf(v, p);
        if (!r || !sameLine(line, r)) break;
        if (ABS(r[0] - x) < distance) { best = p; distance = ABS(r[0] - x); }
      }
      return best;
    }
    function holds(list, node) {
      var i;
      for (i = 0; i < list.length; i++) if (list[i] === node) return true;
      return false;
    }
    // The place nearest x on the next or previous line or paragraph, or the document's edge when there is none.
    function across(v, p, forward, paragraph, x) {
      var from = rectOf(v, p), own = paragraph ? run(v, p.n, true).leaves : null, n = p, r;
      if (!from) return null;
      while ((n = step(v, n, forward))) {
        r = rectOf(v, n);
        if (r && (paragraph ? !holds(own, n.n) : !sameLine(from, r))) return nearest(v, n, forward, x);
      }
      return documentEdge(v, p, forward);
    }
    // What a Page Up or Page Down goes: most of the height seen of the nearest box around a place that scrolls up and
    // down, else of the window.
    var PAGE_SHARE = 0.875;
    function pageHeight(v, node) {
      var e, overflow;
      for (e = PARENT(node); e; e = PARENT(e)) {
        if (KIND(e) === 11) e = HOST(e);
        if (KIND(e) !== 1) break;
        overflow = styleOf(v, e).overflowY;
        if ((overflow === 'auto' || overflow === 'scroll') && SCROLL_HEIGHT(e) > CLIENT_HEIGHT(e)) return CLIENT_HEIGHT(e) * PAGE_SHARE;
      }
      return INNER_HEIGHT(g) * PAGE_SHARE;
    }
    // The place nearest x on the last line no further than a distance from a place's line, going on in the direction (the
    // next line at least).  Where no line is beyond that distance, the document's edge, as Chromium does.
    function paged(v, p, forward, distance, x) {
      var from = rectOf(v, p), line = from, n = p, found = null, r;
      if (!from) return null;
      // In vertical lines a page goes to the document's edge, as Chromium's does: no line there is a page down it.
      if (from[3]) return documentEdge(v, p, forward);
      while ((n = step(v, n, forward))) {
        r = rectOf(v, n);
        if (!r || sameLine(line, r)) continue;
        if (found && ABS(r[1] - from[1]) > distance) return nearest(v, found, forward, x);
        found = n;
        line = r;
      }
      return documentEdge(v, p, forward);
    }
    // Whether "right" means forward at a place: the direction of the character there, else of its element.
    function forwardRight(v, p, character) {
      var data, unit, element = character ? PARENT(p.n) : blockOf(v, p.n);
      if (character && isText(p.n)) {
        data = DATA(p.n);
        unit = data[p.o < data.length ? p.o : p.o - 1] || '';
        if (REGEXP_TEST(RTL, unit)) return false;
        if (REGEXP_TEST(LETTER, unit)) return true;
      }
      return styleOf(v, element).direction !== 'rtl';
    }
    // The start of a selection's move: a place at the end of a text whose next text is drawn at the same point is that text's start.
    function canonical(v, node, offset) {
      var next, a, b;
      if (KIND(node) !== 3 || offset !== DATA(node).length || !reached(v, node)) return [node, offset];
      next = nextLeaf(v, node);
      if (!next || !isText(next) || blockOf(v, next) !== blockOf(v, node)) return [node, offset];
      a = rectOf(v, place(node, offset));
      b = rectOf(v, startOf(next));
      return a && b && samePlace(a, b) ? [next, 0] : [node, offset];
    }
    // What a press of the pointer selects at a point (selection-pointer.js), as [start node, offset, end node, offset]:
    // the whole of an element around the node under the pointer (hit, or null) whose user-select is all; else the word (unit
    // 2) or the paragraph (4) there.  Null for none of them.
    SELECTION.unit = function (doc, node, offset, unit, hit) {
      var v = view(doc, node), top, p, a, b, r, lo, hi, index, x, y;
      if (!v.root) return null;
      top = hit && allAround(v, hit);
      if (top) {
        a = placeOf(v, top, 0);
        b = placeOf(v, top, Infinity);
        if (a && b && within(top, a.n) && within(top, b.n)) return between(a, b);
      }
      if (!unit) return null;
      p = placeOf(v, node, offset);
      if (!p) return null;
      r = around(v, p, unit !== 4);
      if (!r) return null;
      lo = r.lo;
      hi = r.hi;
      if (unit === 4) return between(before(r, lo), after(r, hi - 1));
      // Right of a line's end the last word is taken: at the paragraph's end, and where the point is at the space a line wrapped at.
      index = r.index < lo ? lo : r.index >= hi ? hi - 1 : r.index;
      if (index > lo && REGEXP_TEST(WHITE, r.text[index])) {
        x = rectOf(v, before(r, index));
        y = rectOf(v, after(r, index));
        if (x && y && !sameLine(x, y)) index--;
      }
      return wordAt(r, index, lo, hi);
    };
    // Where modify() takes a selection's focus: {forward, anchor, focus, column} (focus is null when it does not move), or
    // null without a place.  The column is the document's x a move by lines or paragraphs keeps: the one given (null: none
    // is kept), else the focus's.  A move by pages is given none.
    SELECTION.modify = function (doc, anchorNode, anchorOffset, focusNode, focusOffset, direction, granularity, column) {
      var v = view(doc, focusNode), p, from, shift = 0, to = null, forward;
      if (!v.root) return null;
      v.things = v.region !== null && isEditable(v.region);
      p = placeOf(v, focusNode, focusOffset);
      if (!p) return null;
      if (direction === 'forward' || direction === 'backward') forward = direction === 'forward';
      else forward = forwardRight(v, p, granularity === 'character') === (direction === 'right');
      if (granularity === 'character') to = step(v, p, forward);
      else if (granularity === 'word' || granularity === 'sentence' || granularity === 'sentenceboundary') to = unit(v, p, forward, granularity);
      else if (granularity === 'line' || granularity === 'paragraph' || granularity === 'page') {
        from = rectOf(v, p);
        // What scrolls the coordinate along the line: x, or in a vertical line y, which sideways-lr runs upward.
        if (from) shift = from[3] ? from[3] * SCROLL_Y(g) : SCROLL_X(g);
        if (column === null && from) column = from[0] + shift;
        if (granularity === 'page') to = paged(v, p, forward, pageHeight(v, p.n), column - shift);
        else to = across(v, p, forward, granularity === 'paragraph', column - shift);
      } else if (granularity === 'lineboundary') to = lineEdge(v, p, forward);
      else if (granularity === 'paragraphboundary') to = paragraphEdge(v, p, forward);
      else to = documentEdge(v, p, forward);
      if (to && !forward) to = upstream(v, to);
      return { forward: forward, anchor: canonical(v, anchorNode, anchorOffset), focus: to && boundary(to), column: column };
    };
  })();
