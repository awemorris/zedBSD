// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Pasting HTML into a rich editing host (contenteditable).  The HTML of the clipboard is cleaned of what could run
  // (clipboard.js), read into a document that runs nothing, rearranged there, and only then are its nodes moved into the host: no
  // markup is ever written into the page's own document, so nothing of it loads or runs before it is clean.  Inline content goes at
  // the caret; blocks split the paragraph the caret is in, their ends joining its two halves; and the styles a copy writes that
  // change nothing where they arrive are taken off again.  pasteHtml answers false only when nothing was changed yet, so that the
  // caller can paste the plain text instead: so it does for HTML past the limits of length, elements, nesting and attributes.
  if (EDITING.put && EDITING.divide && typeof g.HTMLElement === 'function' && typeof g.CSSStyleDeclaration === 'function') (function () {
    var isText = EDITING.isText, isElement = EDITING.isElement, isBreak = EDITING.isBreak, index = EDITING.index,
        childAt = EDITING.childAt, within = EDITING.within, style = EDITING.style, length = EDITING.length, adjacent = EDITING.adjacent,
        nothing = EDITING.nothing, squeeze = EDITING.squeeze, rebalance = EDITING.rebalance, held = EDITING.held, put = EDITING.put,
        pull = EDITING.pull, prune = EDITING.prune, write = EDITING.write;
    var PARENT = EDITING.PARENT, FIRST = EDITING.FIRST, LAST = EDITING.LAST, NEXT = EDITING.NEXT, PREVIOUS = EDITING.PREVIOUS,
        DATA = EDITING.DATA, NAME = EDITING.NAME, OWNER = EDITING.OWNER, CREATE_TEXT = EDITING.CREATE_TEXT;
    var KIND = NODE_KIND;
    var DOCUMENT_BODY = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'body').get);
    var TEMPLATE_CONTENT = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLTemplateElement.prototype, 'content').get);
    var TEXT_CONTENT = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'textContent').get);
    var ATTRIBUTE_NAMES = UNCURRY(g.Element.prototype.getAttributeNames), GET_ATTRIBUTE = UNCURRY(g.Element.prototype.getAttribute),
        SET_ATTRIBUTE = UNCURRY(g.Element.prototype.setAttribute), REMOVE_ATTRIBUTE = UNCURRY(g.Element.prototype.removeAttribute);
    var HTML_STYLE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLElement.prototype, 'style').get);
    var STYLE_PROTO = g.CSSStyleDeclaration.prototype;
    var VALUE = UNCURRY(STYLE_PROTO.getPropertyValue), PRIORITY = UNCURRY(STYLE_PROTO.getPropertyPriority),
        SET_PROPERTY = UNCURRY(STYLE_PROTO.setProperty), REMOVE_PROPERTY = UNCURRY(STYLE_PROTO.removeProperty);
    var FROM_CODE_POINT = String.fromCodePoint, PARSE_INT = parseInt;
    var HTML_NS = 'http://www.w3.org/1999/xhtml';
    var INSERT = 0, PARAGRAPH = 3;
    // The elements whose content a parse reads as text.
    var RAW_TEXT = { __proto__: null, iframe: 1, noembed: 1, noframes: 1, xmp: 1, plaintext: 1 };

    // The elements that are blocks on their own; the ones whose only child they are is taken off with its text style; the ones whose
    // children are blocks, which an inline element around them is carried into; the ones a paragraph of the host is not split in.
    var BLOCKISH = { __proto__: null, address: 1, article: 1, aside: 1, blockquote: 1, caption: 1, center: 1, dd: 1, details: 1, dir: 1,
        div: 1, dl: 1, dt: 1, fieldset: 1, figcaption: 1, figure: 1, footer: 1, h1: 1, h2: 1, h3: 1, h4: 1, h5: 1, h6: 1, header: 1,
        hr: 1, legend: 1, li: 1, main: 1, menu: 1, nav: 1, ol: 1, p: 1, pre: 1, section: 1, summary: 1, table: 1, tbody: 1, td: 1,
        tfoot: 1, th: 1, thead: 1, tr: 1, ul: 1, listing: 1 };
    var WRAPPERS = { __proto__: null, div: 1, section: 1, article: 1, main: 1, header: 1, footer: 1, aside: 1, nav: 1 };
    var CONTAINERS = { __proto__: null, ul: 1, ol: 1, table: 1, tbody: 1, thead: 1, tfoot: 1, tr: 1 };
    var UNSPLITTABLE = { __proto__: null, li: 1, td: 1, th: 1, caption: 1, summary: 1, dt: 1, dd: 1, figcaption: 1, legend: 1, pre: 1, form: 1 };
    var HEADINGS = { __proto__: null, h1: 1, h2: 1, h3: 1, h4: 1, h5: 1, h6: 1 };
    var PRESERVING = { __proto__: null, pre: 1, listing: 1, textarea: 1 };
    var UNITS = { __proto__: null, br: 1, img: 1, input: 1, textarea: 1, select: 1, button: 1, video: 1, audio: 1, canvas: 1, iframe: 1, svg: 1, math: 1 };
    // The properties of a block's text that are carried to what is left of it when it joins a line.
    var TEXT_STYLE = ['color', 'background-color', 'font-family', 'font-size', 'font-weight', 'font-style', 'font-variant-caps', 'font-stretch',
        'text-decoration-line', 'text-decoration-style', 'text-decoration-color', 'letter-spacing', 'word-spacing',
        'text-transform', 'white-space'];
    // The properties a copy writes on an element that are looked at where it arrives, and the ones of them that are inherited.
    var INHERITED_NAMES = ['color', 'font-family', 'font-size', 'font-weight', 'font-style', 'font-stretch', 'font-variant',
        'font-variant-caps', 'font-variant-ligatures', 'font-variant-numeric', 'font-variant-east-asian', 'font-variant-alternates',
        'font-variant-position', 'font-variant-emoji', 'font-kerning', 'font-size-adjust', 'font-feature-settings',
        'font-variation-settings', 'font-optical-sizing', 'font-language-override', 'line-height', 'letter-spacing', 'word-spacing',
        'text-indent', 'text-transform', 'text-align', 'text-align-last', 'white-space', 'white-space-collapse', 'text-wrap',
        'text-wrap-mode', 'text-wrap-style', 'orphans', 'widows', '-webkit-text-stroke-width'];
    var OWN_NAMES = ['background-attachment', 'background-clip', 'background-color', 'background-image', 'background-origin',
        'background-position', 'background-position-x', 'background-position-y', 'background-repeat', 'background-size',
        'text-decoration-line', 'text-decoration-style', 'text-decoration-color', 'text-decoration-thickness', 'float'];
    var CHECKED = nodeArray(), INHERITED = { __proto__: null }, CAMEL = { __proto__: null };
    // The most elements of a paste whose styles are tidied.
    var TIDY_LIMIT = 10000;
    // A longer style attribute is taken off: reading its properties costs the square of its declarations.
    var STYLE_LIMIT = 8192;
    // Taking blocks out of the formatting around them copies that formatting into each of them, and taking a wrapper off writes its
    // text style into each of its children, so that small HTML can ask for millions of elements or characters.  Where the copies and
    // the blocks they go into would be more than WORK_LIMIT, the formatting stays around the blocks; past WRITTEN_LIMIT characters
    // of attributes, the formatting or the wrapper stays.
    var WORK_LIMIT = 3000, WRITTEN_LIMIT = 204800;
    // HTML past any of these is not pasted with its form: the plain text goes instead.  The length and the start tags are counted
    // before the HTML is parsed, for a parser takes the square of the depth of the elements it opens; the nesting, the elements
    // and the attributes after one parse, before anything is made of them.  Each is several times that of a few pages of an
    // ordinary document, and a table of some hundreds of rows is within them.
    var LENGTH_LIMIT = 393216, ELEMENT_LIMIT = 10000, DEPTH_LIMIT = 128, ATTRIBUTE_LIMIT = 40000, OWN_ATTRIBUTE_LIMIT = 256,
        START_TAG = /<[a-zA-Z]/g;

    function camel(name) {
      var out = '', i, up = false;
      if (name === 'float') return 'cssFloat';
      if (name[0] === '-') name = STRING_SLICE(name, 1);
      for (i = 0; i < name.length; i++) {
        if (name[i] === '-') { up = true; continue; }
        out += up ? STRING_TO_UPPER_CASE(name[i]) : name[i];
        up = false;
      }
      return out;
    }
    (function () {
      var i;
      for (i = 0; i < INHERITED_NAMES.length; i++) { CHECKED[CHECKED.length] = INHERITED_NAMES[i]; INHERITED[INHERITED_NAMES[i]] = 1; }
      for (i = 0; i < OWN_NAMES.length; i++) CHECKED[CHECKED.length] = OWN_NAMES[i];
      for (i = 0; i < CHECKED.length; i++) CAMEL[CHECKED[i]] = camel(CHECKED[i]);
    })();

    function isHtml(element) { return ELEMENT_NAMESPACE(element) === HTML_NS; }
    function blank(text) { return REGEXP_TEST(BLANK_TEXT, text); }
    var BLANK_TEXT = /^[ \t\n\r\f]*$/, SPACE_RUN = /[ \t\n\r\f]+/g, KEPT_SPACE = /^pre|^break|^preserve/, HEX = /^[0-9a-fA-F]$/,
        CSS_SPACE = /^[ \t\n\r\f]$/;

    // ---- What a pasted node may not keep: the URLs that run or carry a document of their own, and the style declarations that
    // name a URL or bind a behaviour.

    // The start of a value with the spaces and controls gone (a URL's parser passes over them), in lower case.
    function packed(value) {
      var text = '', i;
      for (i = 0; i < value.length && text.length < 16; i++) if (value[i] > ' ') text += value[i];
      return STRING_TO_LOWER_CASE(text);
    }
    // A text of CSS with its escapes read, in lower case.
    function unescaped(text) {
      var out = '', i, c, hex, code;
      if (STRING_INDEX_OF(text, '\\') < 0) return STRING_TO_LOWER_CASE(text);
      for (i = 0; i < text.length; i++) {
        c = text[i];
        if (c !== '\\') { out += c; continue; }
        hex = '';
        while (hex.length < 6 && i + 1 < text.length && REGEXP_TEST(HEX, text[i + 1])) hex += text[++i];
        if (hex !== '') {
          if (i + 1 < text.length && REGEXP_TEST(CSS_SPACE, text[i + 1])) i++;
          code = PARSE_INT(hex, 16);
          out += code > 0 && code <= 0x10FFFF ? FROM_CODE_POINT(code) : '\uFFFD';
        } else if (i + 1 < text.length) {
          c = text[++i];
          if (c !== '\n' && c !== '\r' && c !== '\f') out += c;
        }
      }
      return STRING_TO_LOWER_CASE(out);
    }
    var LOADERS = ['url(', 'image-set(', 'image(', 'src(', 'expression(', 'javascript:', '@import'];
    function loads(text) {
      var plain = unescaped(text), i;
      for (i = 0; i < LOADERS.length; i++) if (STRING_INDEX_OF(plain, LOADERS[i]) >= 0) return true;
      return false;
    }
    // Whether a declaration ("name: value") goes: one that loads, or binds a behaviour.
    function refused(declaration) {
      var colon = STRING_INDEX_OF(declaration, ':'), name;
      if (loads(declaration)) return true;
      if (colon < 0) return false;
      name = unescaped(STRING_SLICE(declaration, 0, colon));
      return STRING_INDEX_OF(name, 'behavior') >= 0 && STRING_INDEX_OF(name, 'scroll') < 0 || STRING_INDEX_OF(name, '-moz-binding') >= 0;
    }
    // The declarations of a style attribute, split at the semicolons outside strings, brackets and comments.
    function declarations(text) {
      var list = nodeArray(), from = 0, i, c, end, quote = '', depth = 0;
      for (i = 0; i < text.length; i++) {
        c = text[i];
        if (c === '\\') { i++; continue; }
        if (quote !== '') {
          if (c === quote || c === '\n') quote = '';
        } else if (c === '"' || c === "'") {
          quote = c;
        } else if (c === '(' || c === '[' || c === '{') {
          depth++;
        } else if ((c === ')' || c === ']' || c === '}') && depth > 0) {
          depth--;
        } else if (c === '/' && text[i + 1] === '*') {
          end = STRING_INDEX_OF(text, '*/', i + 2);
          i = end < 0 ? text.length : end + 1;
        } else if (c === ';' && depth === 0) {
          list[list.length] = STRING_SLICE(text, from, i);
          from = i + 1;
        }
      }
      list[list.length] = STRING_SLICE(text, from);
      return list;
    }
    function safeStyle(element, text) {
      var list = declarations(text), kept = '', changed = false, i;
      for (i = 0; i < list.length; i++) {
        if (refused(list[i])) changed = true;
        else if (!blank(list[i])) kept += list[i] + ';';
      }
      if (!changed && !loads(text)) return;
      if (kept === '' || loads(kept)) REMOVE_ATTRIBUTE(element, 'style');
      else SET_ATTRIBUTE(element, 'style', kept);
    }
    function safeAttributes(element, name) {
      var names = ATTRIBUTE_NAMES(element), attribute, lower, value, start, i;
      for (i = 0; i < names.length; i++) {
        attribute = names[i];
        lower = STRING_TO_LOWER_CASE(attribute);
        if (STRING_SLICE(lower, 0, 2) === 'on' || lower === 'is') { REMOVE_ATTRIBUTE(element, attribute); continue; }
        value = GET_ATTRIBUTE(element, attribute);
        if (lower === 'style') {
          if (value.length > STYLE_LIMIT) REMOVE_ATTRIBUTE(element, attribute);
          else safeStyle(element, value);
          continue;
        }
        if (lower === 'href' || lower === 'xlink:href' || lower === 'action' || lower === 'formaction' ||
            (lower === 'src' && (name === 'iframe' || name === 'frame'))) {
          start = packed(value);
          if (STRING_SLICE(start, 0, 11) === 'javascript:' || STRING_SLICE(start, 0, 9) === 'vbscript:' ||
              (STRING_SLICE(start, 0, 5) === 'data:' && !(name === 'image' && STRING_SLICE(start, 0, 11) === 'data:image/')))
            REMOVE_ATTRIBUTE(element, attribute);
        } else if (lower === 'src' || lower === 'srcset' || lower === 'poster' || lower === 'background') {
          if (STRING_INDEX_OF(STRING_TO_LOWER_CASE(value), 'javascript:') >= 0) REMOVE_ATTRIBUTE(element, attribute);
        }
      }
    }

    // ---- Walking and rearranging the parsed document.

    // The node after a node in a tree's order, inside what is below it when asked; null at the end of root.
    function following(root, node, inside) {
      if (inside && FIRST(node)) return FIRST(node);
      while (node !== root) {
        if (NEXT(node)) return NEXT(node);
        node = PARENT(node);
      }
      return null;
    }
    function elementsUnder(root) {
      var list = nodeArray(), node;
      for (node = following(root, root, true); node; node = following(root, node, true)) if (isElement(node)) list[list.length] = node;
      return list;
    }
    function childrenOf(node) {
      var list = nodeArray(), c;
      for (c = FIRST(node); c; c = NEXT(c)) list[list.length] = c;
      return list;
    }
    function unwrap(element) {
      var parent = PARENT(element), c;
      while ((c = FIRST(element))) if (!put(parent, c, element)) break;
      pull(element);
    }
    // Whether an element is inside a select of a tree.
    function inSelect(root, element) {
      var e;
      for (e = PARENT(element); e && e !== root; e = PARENT(e)) if (NAME(e) === 'select') return true;
      return false;
    }
    // Takes out comments, style elements, the elements cleaning takes out and what may not be kept of each element; a custom
    // element is its content alone.  Text read raw inside a select goes, for a parser that drops the element there would read it
    // as markup.
    function sweep(body) {
      var node = FIRST(body), next, name;
      while (node) {
        if (!isElement(node)) {
          next = following(body, node, false);
          if (KIND(node) === 8) pull(node);
          node = next;
          continue;
        }
        name = STRING_TO_LOWER_CASE(NAME(node));
        if (name === 'style' || (EDITING.dropped && EDITING.dropped[name] === 1)) {
          next = following(body, node, false);
          pull(node);
        } else if (isHtml(node) && STRING_INDEX_OF(name, '-') >= 0) {
          next = FIRST(node) ? FIRST(node) : following(body, node, false);
          unwrap(node);
        } else {
          safeAttributes(node, name);
          if (RAW_TEXT[name] === 1 && inSelect(body, node)) while (FIRST(node)) pull(FIRST(node));
          next = following(body, node, true);
        }
        node = next;
      }
    }
    function displayOf(element) { return isHtml(element) ? VALUE(HTML_STYLE(element), 'display') : ''; }
    function blockish(node) {
      var display;
      if (!node || !isElement(node)) return false;
      display = displayOf(node);
      if (display !== '') return STRING_SLICE(display, 0, 6) !== 'inline' && display !== 'none' && display !== 'contents';
      return isHtml(node) && BLOCKISH[NAME(node)] === 1;
    }
    // Whether white space in a node's element is kept as written.
    function preserved(body, node, known) {
      var path = nodeArray(), e, result = false, i;
      for (e = PARENT(node); e && e !== body; e = PARENT(e)) {
        if (WEAK_MAP_GET(known, e) !== undefined) { result = WEAK_MAP_GET(known, e); break; }
        path[path.length] = e;
        if (PRESERVING[NAME(e)] === 1 || (isHtml(e) && (REGEXP_TEST(KEPT_SPACE, VALUE(HTML_STYLE(e), 'white-space'))))) { result = true; break; }
      }
      for (i = 0; i < path.length; i++) WEAK_MAP_SET(known, path[i], result);
      return result;
    }
    function collapse(data) {
      var out = '', from = 0, m;
      SPACE_RUN.lastIndex = 0;
      while ((m = REGEXP_EXEC(SPACE_RUN, data)) !== null) {
        out += STRING_SLICE(data, from, m.index) + ' ';
        from = m.index + m[0].length;
      }
      return out + STRING_SLICE(data, from);
    }
    function setText(node, text) { if (text !== DATA(node)) write(node, 0, length(node), text); }
    // Runs white space together as it is drawn, and takes out the white space at the edges of blocks.
    function spaces(body) {
      var known = new SAFE_WEAK_MAP(), texts = nodeArray(), node, i, data, parent, block, previous, next, c, hasBlocks = false;
      for (node = following(body, body, true); node; node = following(body, node, true)) if (isText(node)) texts[texts.length] = node;
      for (c = FIRST(body); c; c = NEXT(c)) if (blockish(c)) hasBlocks = true;
      for (i = 0; i < texts.length; i++) {
        node = texts[i];
        if (preserved(body, node, known)) continue;
        data = collapse(DATA(node));
        parent = PARENT(node);
        previous = PREVIOUS(node);
        next = NEXT(node);
        block = parent !== body && blockish(parent);
        if (data !== '' && data[0] === ' ' && (previous ? blockish(previous) : block)) data = STRING_SLICE(data, 1);
        if (data !== '' && data[data.length - 1] === ' ' && (next ? blockish(next) : block)) data = STRING_SLICE(data, 0, data.length - 1);
        if (hasBlocks && parent === body && data === ' ' && !(previous && next)) data = '';
        if (data === '') pull(node);
        else setText(node, data);
      }
    }
    // The style declarations of an element's text: {name, text, important}.
    function textDeclarations(element, bare) {
      var out = nodeArray(), declared, value, important, i;
      if (!isHtml(element)) return out;
      declared = HTML_STYLE(element);
      for (i = 0; i < TEXT_STYLE.length; i++) {
        value = VALUE(declared, TEXT_STYLE[i]);
        if (value === '') continue;
        important = !bare && PRIORITY(declared, TEXT_STYLE[i]) !== '';
        out[out.length] = { __proto__: null, name: TEXT_STYLE[i],
                            text: TEXT_STYLE[i] + ': ' + value + (important ? ' !important' : '') + ';' };
      }
      return out;
    }
    function joined(list) {
      var out = '', i;
      for (i = 0; i < list.length; i++) out += (out === '' ? '' : ' ') + list[i].text;
      return out;
    }
    // The style declarations of an element's text, as an attribute's value.
    function textStyle(element) { return joined(textDeclarations(element)); }
    function span(document, text) {
      var made = NATIVE_CREATE_ELEMENT(document, 'span');
      SET_ATTRIBUTE(made, 'style', text);
      return made;
    }
    // Carries an element's text style into its children, so that it can be taken off.  A child keeps what it declares itself: a
    // parent's priority ranks among its own declarations and is not inherited, so it is not handed down either.  False past the characters that may be written; what was carried stays, and the
    // element is not to be taken off.
    function carryStyle(element, budget) {
      var given = textDeclarations(element, true), all, kids, own, declared, prefix, wrap, i, j, c;
      if (given.length === 0) return true;
      all = joined(given);
      kids = childrenOf(element);
      for (i = 0; i < kids.length; i++) {
        c = kids[i];
        if (isElement(c)) {
          if (!isHtml(c)) continue;
          declared = HTML_STYLE(c);
          prefix = '';
          for (j = 0; j < given.length; j++) {
            if (VALUE(declared, given[j].name) !== '') continue;
            prefix += (prefix === '' ? '' : ' ') + given[j].text;
          }
          if (prefix === '') continue;
          budget.written += prefix.length;
          if (budget.written > WRITTEN_LIMIT) return false;
          own = GET_ATTRIBUTE(c, 'style');
          SET_ATTRIBUTE(c, 'style', own === null ? prefix : prefix + ' ' + own);
        } else if (isText(c) && !blank(DATA(c))) {
          budget.written += all.length;
          if (budget.written > WRITTEN_LIMIT) return false;
          wrap = span(OWNER(element), all);
          put(element, wrap, c);
          put(wrap, c, null);
        }
      }
      return true;
    }
    function hasBlockChild(element) {
      var c;
      for (c = FIRST(element); c; c = NEXT(c)) if (blockish(c)) return true;
      return false;
    }
    // Whether an element is an inline one that blocks are taken out of when one is in it.
    function inlineAround(element) { return !blockish(element) && UNITS[NAME(element)] !== 1 && isHtml(element); }
    // The characters of an element's attributes, which each copy of it takes.
    function attributeSize(element) {
      var names = ATTRIBUTE_NAMES(element), size = 0, i;
      for (i = 0; i < names.length; i++) size += names[i].length + GET_ATTRIBUTE(element, names[i]).length;
      return size;
    }
    // Whether taking the blocks of list (the body's elements, in order) out of the inline elements around them stays within the
    // limits, counted before anything is moved: how many copies each run of inline nodes gets, and how many blocks are walked.
    function affordable(body, list, budget) {
      var holds = new SAFE_WEAK_MAP(), depth = new SAFE_WEAK_MAP(), size = new SAFE_WEAK_MAP(),
          work = 0, written = 0, e, c, i, levels, chars, runs, inRun, outer, apart;
      // Which elements will hold a block once what is inside them is taken apart.
      for (i = list.length - 1; i >= 0; i--) {
        e = list[i];
        for (c = FIRST(e); c; c = NEXT(c)) {
          if (!blockish(c) && !(isElement(c) && inlineAround(c) && WEAK_MAP_GET(holds, c) === true)) continue;
          WEAK_MAP_SET(holds, e, true);
          break;
        }
      }
      WEAK_MAP_SET(depth, body, 0);
      WEAK_MAP_SET(size, body, 0);
      for (i = 0; i < list.length; i++) {
        e = list[i];
        outer = PARENT(e);
        apart = inlineAround(e) && WEAK_MAP_GET(holds, e) === true;
        levels = WEAK_MAP_GET(depth, outer) + (apart ? 1 : 0);
        chars = WEAK_MAP_GET(size, outer) + (apart ? attributeSize(e) : 0);
        WEAK_MAP_SET(depth, e, levels);
        WEAK_MAP_SET(size, e, chars);
        if (levels === 0 || !(apart || blockish(e))) continue;
        runs = 0;
        inRun = false;
        for (c = FIRST(e); c; c = NEXT(c)) {
          if (blockish(c) || (isElement(c) && inlineAround(c) && WEAK_MAP_GET(holds, c) === true)) { inRun = false; continue; }
          if (!inRun) runs++;
          inRun = true;
        }
        work += levels * (runs + (apart ? 0 : 1));
        written += chars * runs;
        if (work > WORK_LIMIT || written > WRITTEN_LIMIT) return false;
      }
      budget.written += written;
      return true;
    }
    // Moves an inline element's copy around what is inside a block, instead of around the block.
    function wrapInside(inline, block, used) {
      var stack = nodeArray(), b, kids, run, c, i;
      stack[0] = block;
      while (stack.length > 0) {
        b = stack[stack.length - 1];
        stack.length = stack.length - 1;
        kids = childrenOf(b);
        run = null;
        if (CONTAINERS[NAME(b)] === 1 || hasBlockChild(b)) {
          for (i = 0; i < kids.length; i++) {
            c = kids[i];
            if (blockish(c) || (isElement(c) && CONTAINERS[NAME(b)] === 1)) {
              run = null;
              stack[stack.length] = c;
            } else if (CONTAINERS[NAME(b)] !== 1) {
              if (!run) {
                run = EDITING.shell(inline, used.count++ === 0);
                put(b, run, c);
              }
              put(run, c, null);
            }
          }
        } else if (kids.length > 0) {
          run = EDITING.shell(inline, used.count++ === 0);
          for (i = 0; i < kids.length; i++) put(run, kids[i], null);
          put(b, run, null);
        }
      }
    }
    function distribute(inline) {
      var parent = PARENT(inline), kids = childrenOf(inline), used = { __proto__: null, count: 0 }, run = null, c, i;
      for (i = 0; i < kids.length; i++) {
        c = kids[i];
        if (blockish(c)) {
          run = null;
          put(parent, c, inline);
          wrapInside(inline, c, used);
        } else {
          if (!run) {
            run = EDITING.shell(inline, used.count++ === 0);
            put(parent, run, inline);
          }
          put(run, c, null);
        }
      }
      pull(inline);
    }
    function bareSpan(element) { return isHtml(element) && NAME(element) === 'span' && ATTRIBUTE_NAMES(element).length === 0; }
    function holdsElement(element) {
      var c;
      for (c = FIRST(element); c; c = NEXT(c)) if (isElement(c)) return true;
      return false;
    }
    // Whether an element wraps what it holds and says nothing else of it: it may be taken off with its text style.
    function wraps(element) {
      return isHtml(element) && WRAPPERS[NAME(element)] === 1 && GET_ATTRIBUTE(element, 'contenteditable') === null;
    }
    // Takes off the wrapper around the whole, and the next one inside it, while its style may be carried.
    function unwrapWhole(body, budget) {
      var only, c, count, name, weight;
      for (;;) {
        only = null;
        count = 0;
        for (c = FIRST(body); c; c = NEXT(c)) {
          if (isText(c) && blank(DATA(c))) continue;
          only = c;
          count++;
        }
        if (count !== 1 || !isElement(only) || !isHtml(only)) return;
        name = NAME(only);
        weight = VALUE(HTML_STYLE(only), 'font-weight');
        // A span of text alone is its own style's holder; taking it off would only make another.
        if (name === 'span' ? !holdsElement(only) : !(wraps(only) || (name === 'b' && (weight === 'normal' || weight === '400')))) return;
        if (!carryStyle(only, budget)) return;
        unwrap(only);
      }
    }
    // The wrapper around the whole goes; blocks come out of inline elements and of the elements that only wrap them, and
    // attribute-less spans go.  What would cost too much stays as it is.
    function flatten(body) {
      var budget = { __proto__: null, written: 0 }, list, e, i, apart;
      unwrapWhole(body, budget);
      list = elementsUnder(body);
      apart = affordable(body, list, budget);
      // Inline elements first, the innermost first.
      for (i = list.length - 1; i >= 0; i--) {
        e = list[i];
        if (!PARENT(e)) continue;
        if (apart && inlineAround(e) && hasBlockChild(e)) distribute(e);
        else if (bareSpan(e)) unwrap(e);
      }
      // Then the wrappers, the outermost first, so that what is in them moves once however deep they are.
      for (i = 0; i < list.length; i++) {
        e = list[i];
        if (!PARENT(e) || !wraps(e) || !hasBlockChild(e)) continue;
        if (!carryStyle(e, budget)) break;
        unwrap(e);
      }
      unwrapWhole(body, budget);
    }
    // Puts the list items that stand alone in the body into a list.
    function listItems(body) {
      var c, next, list = null;
      for (c = FIRST(body); c; c = next) {
        next = NEXT(c);
        if (!isElement(c) || NAME(c) !== 'li') { if (!isText(c) || !blank(DATA(c))) list = null; continue; }
        if (!list) {
          list = NATIVE_CREATE_ELEMENT(OWNER(body), 'ul');
          put(body, list, c);
        }
        put(list, c, null);
      }
    }

    // ---- Putting it into the host.

    // The body as units: each block, and each run of inline nodes between them.
    function unitsOf(body) {
      var units = nodeArray(), run = null, kids = childrenOf(body), c, i;
      for (i = 0; i < kids.length; i++) {
        c = kids[i];
        if (blockish(c)) {
          units[units.length] = { __proto__: null, el: c, nodes: null };
          run = null;
        } else {
          if (!run) {
            run = { __proto__: null, el: null, nodes: nodeArray() };
            units[units.length] = run;
          }
          run.nodes[run.nodes.length] = c;
        }
      }
      return units;
    }
    // Whether a unit joins the line at its side of the caret.
    function soft(unit, host, block) {
      var name;
      if (!unit.el) return true;
      name = NAME(unit.el);
      if (name === 'p' || name === 'div') return GET_ATTRIBUTE(unit.el, 'contenteditable') === null;
      if (name === 'pre') return STRING_INDEX_OF(TEXT_CONTENT(unit.el), '\n') < 0;
      return HEADINGS[name] === 1 && block !== host && NAME(block) === name;
    }
    // The nodes a unit joins a line with: what it holds, with its text style.
    function contents(unit) {
      var kids, given, wrap, i;
      if (!unit.el) return unit.nodes;
      kids = childrenOf(unit.el);
      if (kids.length > 1 && isBreak(kids[kids.length - 1])) { pull(kids[kids.length - 1]); kids.length = kids.length - 1; }
      given = HEADINGS[NAME(unit.el)] === 1 ? '' : textStyle(unit.el);
      if (given === '' || kids.length === 0) return kids;
      wrap = span(OWNER(unit.el), given);
      for (i = 0; i < kids.length; i++) put(wrap, kids[i], null);
      kids = nodeArray();
      kids[0] = wrap;
      return kids;
    }
    // The nodes a unit is put in as it is.
    function whole(unit) {
      var list;
      if (!unit.el) return unit.nodes;
      list = nodeArray();
      list[0] = unit.el;
      return list;
    }
    // Moves nodes into the host before a child, noting what went in.
    function place(state, parent, nodes, before) {
      var i;
      if (before && PARENT(before) !== parent) before = null;
      for (i = 0; i < nodes.length; i++) {
        if (!put(parent, nodes[i], before)) break;
        state.roots[state.roots.length] = nodes[i];
        if (!state.first) state.first = nodes[i];
        state.last = nodes[i];
      }
    }
    // The boundary at a place in the host as a parent and the node after it, a text being split there.
    function boundary(node, offset) {
      var made, parent, size;
      if (!isText(node)) return { __proto__: null, parent: node, next: childAt(node, offset) };
      size = length(node);
      parent = PARENT(node);
      if (offset <= 0) return { __proto__: null, parent: parent, next: node };
      if (offset >= size) return { __proto__: null, parent: parent, next: NEXT(node) };
      made = CREATE_TEXT(OWNER(node), STRING_SLICE(DATA(node), offset));
      put(parent, made, NEXT(node));
      write(node, offset, size - offset, '');
      return { __proto__: null, parent: PARENT(node), next: made };
    }
    // Takes a boundary out of the inline elements between it and stop, splitting each; passed lists what may be left empty.
    function leaveInline(node, offset, stop, passed) {
      var b = boundary(node, offset), parent = b.parent, next = b.next, copy, c, after;
      while (parent !== stop && PARENT(parent) && isEditable(parent)) {
        passed[passed.length] = parent;
        if (!next) {
          next = NEXT(parent);
        } else if (next === FIRST(parent)) {
          next = parent;
        } else {
          copy = EDITING.shell(parent, false);
          put(PARENT(parent), copy, NEXT(parent));
          for (c = next; c; c = after) {
            after = NEXT(c);
            put(copy, c, null);
          }
          passed[passed.length] = copy;
          next = copy;
        }
        parent = PARENT(parent);
      }
      return { __proto__: null, parent: parent, next: next };
    }
    // Keeps the white space at both ends of what went in drawn as typed.
    function joins(host, node, forward) {
      var at, near;
      if (!node || !within(host, node)) return;
      if (isText(node)) rebalance(host, node, forward ? length(node) : 0, forward ? length(node) : 0);
      at = index(node) + (forward ? 1 : 0);
      near = adjacent(host, PARENT(node), at, forward);
      if (near && isText(near)) rebalance(host, near, forward ? 0 : length(near), forward ? 0 : length(near));
    }
    // Takes out the line break after what went in that only held its line open.
    function release(host, node) {
      var br;
      if (!node || isBreak(node) || !within(host, node)) return;
      br = NEXT(node);
      if (isBreak(br) && nothing(host, PARENT(br), index(br) + 1, true)) pull(br);
    }
    // Puts inline nodes at a boundary of the host.
    function inline(state, host, node, offset, block, nodes) {
      var passed = nodeArray(), b, i, formatted = false;
      for (i = 0; i < nodes.length; i++) if (isElement(nodes[i]) && !isBreak(nodes[i])) formatted = true;
      b = formatted ? leaveInline(node, offset, block, passed) : boundary(node, offset);
      place(state, b.parent, nodes, b.next);
      for (i = 0; i < passed.length; i++) if (within(host, passed[i])) prune(host, passed[i]);
    }
    // Whether nothing but the block's last line break follows a boundary.
    function atEnd(host, node, offset) {
      var near;
      if (nothing(host, node, offset, true)) return true;
      if (isText(node) && offset < length(node)) return false;
      near = adjacent(host, node, offset, true, true);
      return isBreak(near) && nothing(host, PARENT(near), index(near) + 1, true);
    }
    // Before which child of a block what joins its end goes: before its last line break.
    function endOf(block) { return isBreak(LAST(block)) ? LAST(block) : null; }
    // The items a list element given as a unit puts into a list: its items and the lists written right in it, as they are, each
    // other block in an item of its own, and each run of text and inline elements between them in one item.
    function itemsOf(unit) {
      var list = childrenOf(unit.el), out = nodeArray(), i, c, item = null;
      for (i = 0; i < list.length; i++) {
        c = list[i];
        if (isElement(c) && (NAME(c) === 'li' || NAME(c) === 'ul' || NAME(c) === 'ol')) {
          out[out.length] = c;
          item = null;
        } else if (blockish(c)) {
          item = NATIVE_CREATE_ELEMENT(OWNER(unit.el), 'li');
          put(item, c, null);
          out[out.length] = item;
          item = null;
        } else {
          // White space alone starts no item.
          if (!item && isText(c) && blank(DATA(c))) continue;
          if (!item) {
            item = NATIVE_CREATE_ELEMENT(OWNER(unit.el), 'li');
            out[out.length] = item;
          }
          put(item, c, null);
        }
      }
      return out;
    }
    // Pastes lists into a list item: the item is split at the caret and their items go between as items of its list.
    function intoList(state, host, item, node, offset, units) {
      var items = nodeArray(), list, parent = PARENT(item), i, j, d, before;
      for (i = 0; i < units.length; i++) {
        list = itemsOf(units[i]);
        for (j = 0; j < list.length; j++) items[items.length] = list[j];
      }
      if (EDITING.vacant(item)) {
        place(state, parent, items, item);
        if (state.roots.length > 0) pull(item);
      } else if (nothing(host, node, offset, false)) {
        place(state, parent, items, item);
      } else if (atEnd(host, node, offset)) {
        place(state, parent, items, NEXT(item));
      } else {
        d = EDITING.divide(host, item, node, offset, function (e) { return EDITING.shell(e, e !== item); });
        if (!d) return;
        before = d.top;
        place(state, parent, items, before);
      }
    }
    // Puts blocks and inline runs at a boundary of the host.
    function blocks(state, host, node, offset, units) {
      var block = EDITING.blockOf(host, node), splittable, name, item, i, n = units.length, lists = true,
          first = 0, last = units.length, parent, before, d, back, merged = null, b, list, kids;
      name = block === host ? '' : NAME(block);
      splittable = block !== host && UNSPLITTABLE[name] !== 1 && STRING_SLICE(style(block).display, 0, 5) !== 'table';
      for (i = 0; i < n; i++) {
        if (!units[i].el || (NAME(units[i].el) !== 'ul' && NAME(units[i].el) !== 'ol')) lists = false;
      }
      item = lists ? EDITING.itemOf(host, node) : null;
      if (item && EDITING.leaves(host, item)) {
        intoList(state, host, item, node, offset, units);
        return;
      }
      if (EDITING.vacant(block)) {
        // A paragraph is replaced; an empty div keeps what goes in.
        if (splittable && name !== 'div') {
          parent = PARENT(block);
          for (i = 0; i < n; i++) place(state, parent, whole(units[i]), block);
          if (state.roots.length > 0) pull(block);
        } else {
          kids = childrenOf(block);
          for (i = 0; i < kids.length; i++) if (isBreak(kids[i]) || (isText(kids[i]) && blank(DATA(kids[i])))) pull(kids[i]);
          for (i = 0; i < n; i++) place(state, block, whole(units[i]), null);
        }
        return;
      }
      if (splittable) {
        parent = PARENT(block);
        if (nothing(host, node, offset, false)) {
          if (soft(units[n - 1], host, block)) last = n - 1;
          for (i = 0; i < last; i++) place(state, parent, whole(units[i]), block);
          if (last < n) place(state, block, contents(units[last]), FIRST(block));
          return;
        }
        if (atEnd(host, node, offset)) {
          before = NEXT(block);
          if (soft(units[0], host, block)) {
            first = 1;
            place(state, block, contents(units[0]), endOf(block));
          }
          for (i = first; i < n; i++) place(state, parent, whole(units[i]), before);
          return;
        }
        d = EDITING.divide(host, block, node, offset, function (e) { return EDITING.shell(e, true); });
        if (!d || !within(host, d.line)) return;
        back = d.line;
        if (soft(units[0], host, block)) {
          first = 1;
          place(state, block, contents(units[0]), endOf(block));
        }
        if (n > first && soft(units[n - 1], host, block)) {
          last = n - 1;
          merged = contents(units[last]);
        }
        for (i = first; i < last; i++) place(state, PARENT(d.top), whole(units[i]), d.top);
        if (merged) place(state, back, merged, FIRST(back));
        return;
      }
      list = nodeArray();
      b = leaveInline(node, offset, block, list);
      for (i = 0; i < n; i++) {
        if (soft(units[i], host, block) && (i === 0 || i === n - 1)) {
          if (i === 1 && n === 2 && soft(units[0], host, block)) {
            kids = nodeArray();
            kids[0] = NATIVE_CREATE_ELEMENT(OWNER(host), 'br');
            place(state, b.parent, kids, b.next);
          }
          place(state, b.parent, contents(units[i]), b.next);
        } else {
          place(state, b.parent, whole(units[i]), b.next);
        }
      }
      for (i = 0; i < list.length; i++) if (within(host, list[i])) prune(host, list[i]);
    }

    // ---- The styles of what went in that change nothing where they are.

    // A value of the computed style of a parent, read once for all its children.  One cache is for one pass over the elements,
    // which changes none of the properties read.
    function parentValue(cache, parent, name) {
      var values = WEAK_MAP_GET(cache, parent), value;
      if (values === undefined) { values = { __proto__: null }; WEAK_MAP_SET(cache, parent, values); }
      if (values[name] === undefined) {
        value = style(parent)[name];
        values[name] = `${value === undefined ? '' : value}`;
      }
      return values[name];
    }
    // What the style attribute of an element declares of the properties that are looked at: {names, values, priorities}.  It
    // depends on the attribute's text alone, so that each text is read once into seen.
    function checkedDeclarations(seen, element) {
      var text = GET_ATTRIBUTE(element, 'style'), given = seen[text], declared, value, i;
      if (given) return given;
      given = seen[text] = { __proto__: null, names: nodeArray(), values: nodeArray(), priorities: nodeArray() };
      declared = HTML_STYLE(element);
      for (i = 0; i < CHECKED.length; i++) {
        value = VALUE(declared, CHECKED[i]);
        if (value === '') continue;
        given.values[given.names.length] = value;
        given.priorities[given.names.length] = PRIORITY(declared, CHECKED[i]);
        given.names[given.names.length] = CHECKED[i];
      }
      return given;
    }
    // Takes off the declarations that leave an element as it would be without them.  last is the last node put in; gives the node
    // that stands for it afterwards.
    function tidyStyles(host, roots, last) {
      var found = nodeArray(), records = nodeArray(), spans = nodeArray(), total = 0, i, j, node, e, root, declared, given, record,
          own, value, name, camelName, keep, written, c, seen = { __proto__: null }, before = new SAFE_WEAK_MAP(),
          after = new SAFE_WEAK_MAP();
      for (i = 0; i < roots.length; i++) {
        root = roots[i];
        for (node = root; node; node = following(root, node, true)) {
          if (!isElement(node) || !within(host, node)) continue;
          if (++total > TIDY_LIMIT) return last;
          if (isHtml(node) && GET_ATTRIBUTE(node, 'style') !== null) found[found.length] = node;
          if (isHtml(node) && NAME(node) === 'span') spans[spans.length] = node;
        }
      }
      for (i = 0; i < found.length; i++) {
        e = found[i];
        declared = HTML_STYLE(e);
        written = GET_ATTRIBUTE(e, 'style');
        if (NAME(e) === 'span' && VALUE(declared, 'display') === 'inline') { REMOVE_PROPERTY(declared, 'display'); written = null; }
        given = checkedDeclarations(seen, e);
        if (given.names.length === 0) continue;
        record = { __proto__: null, element: e, names: given.names, values: given.values, priorities: given.priorities,
            before: nodeArray(), around: nodeArray(), written: written, kept: 0 };
        own = style(e);
        for (j = 0; j < given.names.length; j++) {
          camelName = CAMEL[given.names[j]];
          record.before[j] = `${own[camelName] === undefined ? '' : own[camelName]}`;
          record.around[j] = parentValue(before, PARENT(e), camelName);
        }
        records[records.length] = record;
      }
      for (i = 0; i < records.length; i++) {
        record = records[i];
        declared = HTML_STYLE(record.element);
        for (j = 0; j < record.names.length; j++) REMOVE_PROPERTY(declared, record.names[j]);
      }
      keep = nodeArray();
      for (i = 0; i < records.length; i++) {
        record = records[i];
        own = style(record.element);
        for (j = 0; j < record.names.length; j++) {
          name = record.names[j];
          camelName = CAMEL[name];
          if (record.before[j] === '') continue;
          value = `${own[camelName] === undefined ? '' : own[camelName]}`;
          // An element that only took its parent's value would take the value the parent keeps.
          if (INHERITED[name] === 1 && value === parentValue(after, PARENT(record.element), camelName))
            value = record.around[j];
          if (value !== record.before[j]) {
            keep[keep.length] = { __proto__: null, element: record.element, name: name, value: record.values[j], priority: record.priorities[j] };
            record.kept++;
          }
        }
      }
      for (i = 0; i < keep.length; i++) SET_PROPERTY(HTML_STYLE(keep[i].element), keep[i].name, keep[i].value, keep[i].priority);
      // An element that keeps all it declared keeps it as it was written.
      for (i = 0; i < records.length; i++)
        if (records[i].written !== null && records[i].kept === records[i].names.length) SET_ATTRIBUTE(records[i].element, 'style', records[i].written);
      for (i = 0; i < found.length; i++) if (GET_ATTRIBUTE(found[i], 'style') === '') REMOVE_ATTRIBUTE(found[i], 'style');
      for (i = spans.length - 1; i >= 0; i--) {
        e = spans[i];
        if (!within(host, e) || !bareSpan(e)) continue;
        c = LAST(e);
        if (e === last && c) last = c;
        unwrap(e);
      }
      return last;
    }

    // Takes off the break a copy puts at its end when what was copied ends a paragraph; whether there was one.
    function lineEnd(body) {
      var last = LAST(body);
      while (last && isText(last) && blank(DATA(last))) last = PREVIOUS(last);
      if (!isBreak(last) || GET_ATTRIBUTE(last, 'class') !== 'Apple-interchange-newline') return false;
      pull(last);
      return true;
    }
    // The children of a parsed document's body, moved into an element of their own that is in no tree.  What is taken apart
    // there is not walked again for the document's lists at each move, however deep it is.
    function detached(document, body) {
      var box = NATIVE_CREATE_ELEMENT(document, 'div'), c;
      while ((c = FIRST(body))) if (!put(box, c, null)) break;
      return box;
    }
    // Whether the HTML of a paste is past the limits above, what templates hold included; nothing is walked further once it is.
    function tooMuch(html) {
      var made, body, root, node, depth, held = nodeArray(), i, tags = 0, elements = 0, attributes = 0, own;
      if (html.length > LENGTH_LIMIT) return true;
      START_TAG.lastIndex = 0;
      while (REGEXP_EXEC(START_TAG, html) !== null) if (++tags > ELEMENT_LIMIT) return true;
      // Everything is read into the body, so that all of it is counted.
      made = native.parseDocument('<body>' + html, 'text/html', false);
      body = made === null ? null : DOCUMENT_BODY(made);
      if (body === null) return false;
      // The body, and then the content of each template found, at the depth the template is at.
      held[0] = { __proto__: null, root: body, depth: 0 };
      for (i = 0; i < held.length; i++) {
        root = held[i].root;
        depth = held[i].depth;
        for (node = root; ;) {
          if (FIRST(node)) { node = FIRST(node); depth++; }
          else {
            while (node !== root && !NEXT(node)) { node = PARENT(node); depth--; }
            if (node === root) break;
            node = NEXT(node);
          }
          if (!isElement(node)) continue;
          own = ATTRIBUTE_NAMES(node).length;
          attributes += own;
          // What is done with one element's attributes takes the square of their number.
          if (++elements > ELEMENT_LIMIT || depth > DEPTH_LIMIT || attributes > ATTRIBUTE_LIMIT || own > OWN_ATTRIBUTE_LIMIT) return true;
          if (isHtml(node) && NAME(node) === 'template') held[held.length] = { __proto__: null, root: TEMPLATE_CONTENT(node), depth: depth };
        }
      }
      return false;
    }
    // Reads the HTML into a document that runs nothing, cleaned and made ready to move; {body, ends}, the body being null when
    // nothing is to be put in and ends saying that a paragraph ends after it; null when it is not read, as it is too much.
    function prepare(html) {
      var clean, made, body, ends;
      if (!EDITING.clean) return null;
      if (tooMuch(html)) return null;
      // A fragment is parsed as the body of a document, so that white space at its start stays.
      if (!REGEXP_TEST(DOCUMENT_START, html)) html = '<body>' + html;
      clean = EDITING.clean(html);
      if (clean === '') return { __proto__: null, body: null, ends: false };
      made = native.parseDocument('<body>' + clean, 'text/html', false);
      body = made === null ? null : DOCUMENT_BODY(made);
      if (body === null) return null;
      body = detached(made, body);
      sweep(body);
      ends = lineEnd(body);
      spaces(body);
      flatten(body);
      listItems(body);
      if (!shown(body)) return { __proto__: null, body: null, ends: ends };
      return { __proto__: null, body: body, ends: ends };
    }
    // Whether anything would be seen of what is under a node: text, a line break, a picture, a rule or a table.
    function shown(root) {
      var node, name;
      for (node = following(root, root, true); node; node = following(root, node, true)) {
        if (isText(node)) { if (length(node) > 0) return true; continue; }
        if (!isElement(node)) continue;
        name = NAME(node);
        if (UNITS[name] === 1 || name === 'hr' || name === 'table') return true;
      }
      return false;
    }
    var DOCUMENT_START = /^\s*<(!doctype|!--|html|head|meta|body)/i;

    // Puts the HTML in place of what is selected in the host; false, with nothing changed, when there is nothing to put.  With
    // alone, which says that the paste has no plain text to put instead, what is selected is then taken out.
    function pasteHtml(host, html, alone) {
      var made, changed;
      if (EDITING.plain(host)) return false;
      made = prepare(html);
      if (!made) return false;
      if (!made.body && !made.ends) return alone ? EDITING.apply(host, INSERT, '') : false;
      if (made.body) {
        changed = putIn(host, made.body);
        if (!changed) return false;
      }
      // A paste that ends a paragraph leaves the caret at the start of the next line.
      if (made.ends) return EDITING.apply(host, PARAGRAPH, '', true) || !!made.body;
      return true;
    }
    // Moves what is in the body into the host, in place of what is selected; false with nothing changed.
    function putIn(host, body) {
      var units, t, at, node, offset, state, block, caret, last, first, only;
      first = FIRST(body);
      // One run of text with no form to it is typed.
      if (isText(first) && !NEXT(first) && STRING_INDEX_OF(DATA(first), '\n') < 0) return EDITING.apply(host, INSERT, DATA(first));
      units = unitsOf(body);
      t = EDITING.plan(host, INSERT);
      if (!t) return false;
      if (t[0] !== t[2] || t[1] !== t[3]) {
        EDITING.erase(host, t, false);
        at = held(host, t[0], t[1]);
        if (!at) return true;
      } else {
        at = [t[0], t[1]];
      }
      t = [at[0], at[1], at[0], at[1]];
      if (isText(at[0])) squeeze(host, t, 0);
      node = t[0];
      offset = t[1];
      block = EDITING.blockOf(host, node);
      state = { __proto__: null, roots: nodeArray(), first: null, last: null };
      only = units.length === 1 && units[0].el && soft(units[0], host, block) && !EDITING.vacant(block) ? units[0] : null;
      if (units.length === 1 && !units[0].el) inline(state, host, node, offset, block, units[0].nodes);
      else if (only) inline(state, host, node, offset, block, contents(only));
      else blocks(state, host, node, offset, units);
      if (!state.last) return true;
      release(host, state.last);
      joins(host, state.first, false);
      joins(host, state.last, true);
      last = tidyStyles(host, state.roots, state.last);
      caret = within(host, last) ? EDITING.caretAfter(host, last) : null;
      if (caret) SELECTION.put(g.document, caret[0], caret[1]);
      return true;
    }
    EDITING.pasteHtml = pasteHtml;
  })();
