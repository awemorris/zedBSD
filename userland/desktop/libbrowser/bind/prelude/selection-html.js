// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The HTML of the document's selection, which a copy and a cut put on the clipboard beside its text: the selected nodes, inside the
  // formatting around them, with the style they are drawn with written in place.  The page's DOM is only read, and only with the built-ins
  // taken before any script of the page ran.
  (function () {
    if (typeof g.Node !== 'function' || typeof g.Element !== 'function' || typeof g.CharacterData !== 'function' || typeof g.getComputedStyle !== 'function' ||
        typeof g.Document !== 'function') return;
    function getter(proto, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name).get); }
    var FIRST = getter(g.Node.prototype, 'firstChild'), NEXT = getter(g.Node.prototype, 'nextSibling'), PREVIOUS = getter(g.Node.prototype, 'previousSibling'),
        DATA = getter(g.CharacterData.prototype, 'data'), BASE_URI = getter(g.Node.prototype, 'baseURI'), DOCUMENT_URL = getter(g.Document.prototype, 'URL'),
        BODY = getter(g.Document.prototype, 'body');
    var ATTRIBUTE_NAMES = UNCURRY(g.Element.prototype.getAttributeNames), GET_ATTRIBUTE = UNCURRY(g.Element.prototype.getAttribute),
        HAS_ATTRIBUTE = UNCURRY(g.Element.prototype.hasAttribute);
    // The computed style, read by its names as the editing of a host reads it.
    var STYLE = g.getComputedStyle;
    var HTML_NS = 'http://www.w3.org/1999/xhtml';
    // The elements that are not copied, those without an end tag, those whose content is read as raw text (not copied), and those
    // whose start tag swallows a line break written right after it.
    var SKIPPED = { __proto__: null, script: 1, style: 1, noscript: 1, template: 1, meta: 1, link: 1, title: 1, head: 1 };
    var VOID = { __proto__: null, area: 1, base: 1, br: 1, col: 1, embed: 1, hr: 1, img: 1, input: 1, keygen: 1, link: 1, meta: 1, param: 1, source: 1, track: 1, wbr: 1 };
    var RAW = { __proto__: null, iframe: 1, noembed: 1, noframes: 1, xmp: 1, plaintext: 1 };
    var NEWLINE = { __proto__: null, pre: 1, listing: 1, textarea: 1 };
    // The media elements, of whose content only the sources are copied: the rest is shown only where they are not supported.
    var MEDIA = { __proto__: null, video: 1, audio: 1 };
    var SOURCES = { __proto__: null, source: 1, track: 1 };
    // What formats what is in it, and so goes along with a part of it.
    var FORMATS = { __proto__: null, b: 1, strong: 1, i: 1, em: 1, u: 1, s: 1, strike: 1, del: 1, ins: 1, code: 1, kbd: 1, samp: 1, 'var': 1, mark: 1, small: 1,
                    big: 1, sub: 1, sup: 1, font: 1, tt: 1, h1: 1, h2: 1, h3: 1, h4: 1, h5: 1, h6: 1, pre: 1 };
    var TABLE_PARTS = { __proto__: null, table: 1, tbody: 1, thead: 1, tfoot: 1, tr: 1, colgroup: 1 };
    // The elements in which white space alone is the markup's indentation, and the displays of the blocks.
    var HOLDERS = { __proto__: null, ul: 1, ol: 1, table: 1, tbody: 1, thead: 1, tfoot: 1, tr: 1, colgroup: 1, dl: 1, select: 1 };
    var BLOCKS = { __proto__: null, block: 1, flex: 1, grid: 1, 'list-item': 1, table: 1, 'table-caption': 1, 'table-cell': 1, 'table-row': 1, 'flow-root': 1,
                   'table-row-group': 1, 'table-header-group': 1, 'table-footer-group': 1, '-webkit-box': 1 };
    // The attributes whose value is a URL, written whole so that it means the same where it is pasted.
    var URLS = { __proto__: null, href: 1, src: 1, poster: 1, action: 1, cite: 1, data: 1, background: 1 };
    // The properties written from the computed style, in the order they are kept in the values of an element.
    var COLOR = 0, BACKGROUND = 1, FAMILY = 2, SIZE = 3, WEIGHT = 4, SLANT = 5, DECORATION = 6, SPACE = 7, ALIGN = 8;
    var PROPERTIES = ['color', 'background-color', 'font-family', 'font-size', 'font-weight', 'font-style', 'text-decoration-line', 'white-space', 'text-align'];
    var NAMES = ['color', 'backgroundColor', 'fontFamily', 'fontSize', 'fontWeight', 'fontStyle', 'textDecorationLine', 'whiteSpace', 'textAlign'];
    // The most elements a selection has for its computed style to be written.
    var STYLED_MOST = 10000;
    var COLLAPSE = /[ \t\n\r\f]+/g, BLANK = /^[ \t\n\r\f]*$/, KEPT = /^pre|^break/, ESCAPED = /[&<>\u00A0]/g, QUOTED = /[&"<>\u00A0]/g, ON = /^on/, TRANSPARENT = /^(|transparent|rgba\(0, 0, 0, 0\))$/;

    function isText(node) { var k = NODE_KIND(node); return k === 3 || k === 4; }
    function isElement(node) { return !!node && NODE_KIND(node) === 1; }
    function name(element) { return ELEMENT_LOCAL_NAME(element); }
    function styleOf(element) { return REFLECT_APPLY(STYLE, g, [element]); }
    function childAt(node, offset) {
      var c = FIRST(node), i;
      for (i = 0; c && i < offset; i++) c = NEXT(c);
      return c;
    }
    function escaped(c) { return c === '&' ? '&amp;' : c === '<' ? '&lt;' : c === '>' ? '&gt;' : c === '"' ? '&quot;' : '&nbsp;'; }
    function escape(text) { return substitute(ESCAPED, text, escaped); }
    function quote(text) { return substitute(QUOTED, text, escaped); }
    function transparent(value) { return REGEXP_TEST(TRANSPARENT, value); }
    function computed(element) {
      var style = styleOf(element), values = nodeArray(), i;
      for (i = 0; i < 9; i++) values[i] = SAFE_STRING(style[NAMES[i]]);
      return values;
    }
    // Whether a text node shows nothing of its own: a comment, or white space alone.
    function idle(node) {
      var k = NODE_KIND(node);
      return k === 8 || k === 7 || (isText(node) && REGEXP_TEST(BLANK, DATA(node)));
    }
    // Whether the range from [node, offset] back to the start of li (forward: on to its end) shows nothing.
    function reaches(li, node, offset, forward) {
      var cur = node, sibling, c, i;
      if (isText(node)) {
        if (!REGEXP_TEST(BLANK, forward ? STRING_SLICE(DATA(node), offset) : STRING_SLICE(DATA(node), 0, offset))) return false;
      } else {
        for (c = forward ? childAt(node, offset) : FIRST(node), i = 0; c && (forward || i < offset); c = NEXT(c), i++) {
          // The line break that holds the line open is no content after it.
          if (!idle(c) && !(forward && isElement(c) && name(c) === 'br' && !NEXT(c))) return false;
        }
      }
      for (; cur && cur !== li; cur = NODE_PARENT(cur)) {
        for (sibling = forward ? NEXT(cur) : PREVIOUS(cur); sibling; sibling = forward ? NEXT(sibling) : PREVIOUS(sibling)) {
          if (!idle(sibling) && !(forward && isElement(sibling) && name(sibling) === 'br' && !NEXT(sibling))) return false;
        }
      }
      return true;
    }
    // The outermost element the selected part goes inside of, or null: the formatting around the whole, a list or a table the
    // selection runs through, and a list whose one item is selected whole.
    function wrapping(common, host, body, points) {
      var e, parent, tag, wrap = null, inner = isElement(common) ? name(common) : '';
      for (e = common; isElement(e) && e !== host && e !== body; e = parent) {
        parent = NODE_PARENT(e);
        if (!isElement(parent)) break;
        if (ELEMENT_NAMESPACE(e) !== HTML_NS) continue;
        tag = name(e);
        if (FORMATS[tag] === 1 || (tag === 'span' && HAS_ATTRIBUTE(e, 'style')) || (tag === 'a' && HAS_ATTRIBUTE(e, 'href')) ||
            ((tag === 'ul' || tag === 'ol') && e === common) || (tag === 'table' && TABLE_PARTS[inner] === 1)) wrap = e;
        if (tag === 'li' && (name(parent) === 'ul' || name(parent) === 'ol') && reaches(e, points[0], points[1], false) && reaches(e, points[2], points[3], true))
          wrap = parent;
      }
      return wrap;
    }
    // The document's ancestors of a point, each mapped to its child on the way to the point's node.
    function chain(node) {
      var map = new SAFE_MAP(), p;
      for (p = NODE_PARENT(node); p; node = p, p = NODE_PARENT(p)) MAP_SET(map, p, node);
      return map;
    }
    // The declarations of an element from its computed values: every one that stands out for the outermost, else those that differ
    // from the parent's; a link keeps its own color and underline.
    function declarations(values, parent, outer, block, link) {
      var out = '', i, v;
      for (i = 0; i < 9; i++) {
        v = values[i];
        if (link && (i === COLOR || i === DECORATION)) continue;
        if (i === BACKGROUND) { if (transparent(v) || (!outer && v === parent[i])) continue; }
        else if (i === DECORATION) { if (v === 'none' || v === '' || (!outer && v === parent[i])) continue; }
        else if (i === SPACE) { if (v === '' || (outer ? v === 'normal' : v === parent[i])) continue; }
        else if (i === ALIGN) { if (!block || v === '' || (outer ? v === 'start' : v === parent[i])) continue; }
        else if (v === '' || (!outer && v === parent[i])) continue;
        out += (out === '' ? '' : ' ') + PROPERTIES[i] + ': ' + v + ';';
      }
      return out;
    }
    // Adds what the elements around an outermost one give it that does not inherit: their background and their underlines.
    function surround(values, from) {
      var e, around;
      for (e = from; isElement(e); e = NODE_PARENT(e)) {
        around = computed(e);
        if (transparent(values[BACKGROUND]) && !transparent(around[BACKGROUND])) values[BACKGROUND] = around[BACKGROUND];
        if (around[DECORATION] !== 'none' && around[DECORATION] !== '') {
          if (values[DECORATION] === 'none' || values[DECORATION] === '') values[DECORATION] = around[DECORATION];
          else if (STRING_INDEX_OF(values[DECORATION], around[DECORATION]) < 0) values[DECORATION] += ' ' + around[DECORATION];
        }
      }
    }
    // The attributes of an element as written, its style with the computed declarations after its own.
    function attributes(element, css, base) {
      var names = ATTRIBUTE_NAMES(element), out = '', i, key, value, styled = false, own, parsed;
      for (i = 0; i < names.length; i++) {
        key = STRING_TO_LOWER_CASE(names[i]);
        if (REGEXP_TEST(ON, key) || key === 'nonce') continue;
        value = GET_ATTRIBUTE(element, names[i]);
        if (key === 'style' && css !== '') {
          own = value;
          if (!REGEXP_TEST(BLANK, own) && !REGEXP_TEST(/;[ \t\n\r\f]*$/, own)) own += ';';
          value = REGEXP_TEST(BLANK, own) ? css : own + ' ' + css;
          styled = true;
        } else if (URLS[key] === 1 && base !== '') {
          parsed = parseURL(value, base);
          if (parsed) value = parsed[0];
        }
        out += ' ' + names[i] + '="' + quote(value) + '"';
      }
      if (!styled && css !== '') out += ' style="' + quote(css) + '"';
      return out;
    }
    // Whether a white space text is between blocks or among the items of a list or a table, so that it is only indentation.
    function indentation(node, parent) {
      var before, after;
      if (HOLDERS[name(parent)] === 1) return true;
      before = PREVIOUS(node);
      after = NEXT(node);
      return (isElement(before) && BLOCKS[styleOf(before).display] === 1) || (isElement(after) && BLOCKS[styleOf(after).display] === 1);
    }

    // The children of a shadow host that are shown, in its slots; null for what hosts no shadow tree.
    function slotsOf(node) { return isElement(node) && SELECTION.slotted ? SELECTION.slotted(node) : null; }

    // What walk() writes: the range's ends, the chains to them, the base URL, and whether the computed style is written.
    function walk(job, first, stop) {
      var out = '', count = 0, frame, c, stack = nodeArray(), top, cs, parent, values, text, from, to, tag, html, css, child, last;
      var points = job.points, styled = job.styled;
      top = { __proto__: null, next: first, stop: stop, close: '', element: null, values: null, style: null, newline: false, mark: 0, content: 0, partial: false,
              slotted: first ? slotsOf(NODE_PARENT(first)) : null, media: false };
      stack[0] = top;
      while (stack.length > 0) {
        frame = stack[stack.length - 1];
        c = frame.next;
        if (!c || c === frame.stop) {
          if (frame.partial && out.length === frame.content) out = STRING_SLICE(out, 0, frame.mark);
          else out += frame.close;
          stack.length--;
          continue;
        }
        frame.next = NEXT(c);
        // A light child of a shadow host that no slot shows, and a media element's content that is not a source.
        if (frame.slotted && !SET_HAS(frame.slotted, c)) continue;
        if (frame.media && !(isElement(c) && SOURCES[name(c)] === 1)) continue;
        parent = frame.element ? frame.element : NODE_PARENT(c);
        if (isText(c)) {
          cs = frame.style ? frame.style : isElement(parent) ? styleOf(parent) : null;
          if (!cs || cs.visibility !== 'visible' || (cs.userSelect === 'none' && !isEditable(parent))) continue;
          from = c === points[0] ? points[1] : 0;
          to = c === points[2] ? points[3] : DATA(c).length;
          text = STRING_SLICE(DATA(c), from, to);
          if (!REGEXP_TEST(KEPT, cs.whiteSpace)) {
            text = substitute(COLLAPSE, text, blank);
            if (REGEXP_TEST(BLANK, text) && isElement(parent) && indentation(c, parent)) continue;
          }
          if (text === '') continue;
          html = escape(text);
          if (frame.newline && out.length === frame.content && text[0] === '\n') html = '\n' + html;
          if (styled && !frame.element && isElement(parent)) {
            values = computed(parent);
            surround(values, NODE_PARENT(parent));
            out += '<span style="' + quote(declarations(values, null, true, false, false)) + '">' + html + '</span>';
          } else {
            out += html;
          }
          continue;
        }
        if (!isElement(c)) continue;
        tag = name(c);
        if (SKIPPED[tag] === 1) continue;
        cs = styleOf(c);
        if (cs.display === 'none' || HAS_ATTRIBUTE(c, 'inert') || (cs.userSelect === 'none' && !isEditable(c))) continue;
        if (VOID[tag] === 1 && cs.visibility !== 'visible') continue;
        count++;
        if (styled && count > STYLED_MOST) return null;
        css = '';
        values = null;
        if (styled) {
          values = computed(c);
          if (!frame.element) surround(values, NODE_PARENT(c));
          css = declarations(values, frame.values, !frame.element, BLOCKS[cs.display] === 1, tag === 'a' && HAS_ATTRIBUTE(c, 'href'));
        }
        from = out.length;
        out += '<' + tag + attributes(c, css, job.base) + '>';
        if (ELEMENT_NAMESPACE(c) === HTML_NS && VOID[tag] === 1) continue;
        // A canvas's content is shown only where canvas is not supported.
        if (RAW[tag] === 1 || (tag === 'canvas' && ELEMENT_NAMESPACE(c) === HTML_NS)) {
          out += '</' + tag + '>';
          continue;
        }
        child = MAP_GET(job.starts, c);
        if (child === undefined) child = c === points[0] ? childAt(c, points[1]) : FIRST(c);
        last = MAP_GET(job.ends, c);
        last = c === points[2] ? childAt(c, points[3]) : last === undefined ? null : NEXT(last);
        stack[stack.length] = { __proto__: null, next: child, stop: last, close: '</' + tag + '>', element: c, values: values, style: cs,
                                newline: NEWLINE[tag] === 1, mark: from, content: out.length,
                                partial: c === points[0] || c === points[2] || MAP_GET(job.starts, c) !== undefined || MAP_GET(job.ends, c) !== undefined,
                                slotted: slotsOf(c), media: MEDIA[tag] === 1 && ELEMENT_NAMESPACE(c) === HTML_NS };
      }
      return out;
    }

    // The HTML of the document's selection, '' for none.
    var ENDS_LINE = /\n$/;
    SELECTION.html = function (doc) {
      var points = SELECTION.points(doc), sn, so, en, eo, common, starts, ends, body, host, wrap, first, stop, job, url, base, out, found, p;
      if (!points) return '';
      sn = points[0];
      so = points[1];
      en = points[2];
      eo = points[3];
      if (sn === en && so === eo) return '';
      starts = chain(sn);
      ends = chain(en);
      // The nearest node holding both ends.
      for (common = sn; common && common !== en && MAP_GET(ends, common) === undefined; common = NODE_PARENT(common));
      if (!common) return '';
      body = BODY(doc);
      host = SELECTION.host(sn);
      p = isText(common) ? NODE_PARENT(common) : common;
      wrap = wrapping(p, host, body, points);
      if (wrap) {
        first = wrap;
        stop = NEXT(wrap);
      } else if (isText(common)) {
        first = common;
        stop = NEXT(common);
      } else {
        found = MAP_GET(starts, common);
        first = found !== undefined ? found : common === sn ? childAt(common, so) : FIRST(common);
        found = MAP_GET(ends, common);
        stop = common === en ? childAt(common, eo) : found === undefined ? null : NEXT(found);
      }
      // A file: document's paths are not given away, whether its URL or its base names them (a srcdoc frame takes its parent's).
      url = DOCUMENT_URL(doc);
      base = BASE_URI(doc);
      if (STRING_SLICE(url, 0, 5) === 'file:' || STRING_SLICE(base, 0, 5) === 'file:') base = '';
      job = { __proto__: null, points: points, starts: starts, ends: ends, base: base, styled: true };
      out = walk(job, first, stop);
      if (out === null) {
        job.styled = false;
        out = walk(job, first, stop);
      }
      if (out === null || out === '') return '';
      // A selection that ends where the next paragraph starts takes the break before it, so that a paste ends its line there.
      if (eo === 0 && sn !== en && REGEXP_TEST(ENDS_LINE, SELECTION.text(doc))) out += '<br class="Apple-interchange-newline">';
      return out;
    };
  })();
