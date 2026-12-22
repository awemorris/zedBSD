// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- XPath: XPathResult, XPathExpression, XPathEvaluator, Document.evaluate / createExpression / createNSResolver.
  // The language is a subset of XPath 1.0 (the parser refuses what is outside it with a SyntaxError):
  //   paths: absolute and relative, / and //, the axes child, descendant, descendant-or-self, self (.), parent (..), attribute (@);
  //   node tests: a name, prefix:name, *, prefix:*, text(), comment(), processing-instruction(), node();
  //   predicates: a number (a position), = != < > <= >=, and, or, |, string and number literals, parentheses;
  //   functions: not true false boolean number string string-length normalize-space contains starts-with concat count
  //   position last name local-name.
  // There is no arithmetic and there are no variables or the other axes.
  (function () {
    if (typeof g.Document !== 'function' || typeof g.Node !== 'function' || 'XPathResult' in g) return;
    var HTML_NS = 'http://www.w3.org/1999/xhtml';
    var XML_NS = 'http://www.w3.org/XML/1998/namespace';
    var XMLNS_NS = 'http://www.w3.org/2000/xmlns/';
    var AXES = { 'child': 1, 'descendant': 1, 'descendant-or-self': 1, 'self': 1, 'parent': 1, 'attribute': 1 };
    var NODE_TYPES = { 'node': 'node', 'text': 'text', 'comment': 'comment', 'processing-instruction': 'pi' };
    // name: [fewest arguments, most arguments (-1: any number)]
    var FUNCTIONS = {
      'not': [1, 1], 'true': [0, 0], 'false': [0, 0], 'boolean': [1, 1], 'number': [0, 1], 'string': [0, 1],
      'string-length': [0, 1], 'normalize-space': [0, 1], 'contains': [2, 2], 'starts-with': [2, 2],
      'concat': [2, -1], 'count': [1, 1], 'position': [0, 0], 'last': [0, 0], 'name': [0, 1], 'local-name': [0, 1]
    };

    function syntaxError(src) {
      return new DOMException("The string '" + src + "' is not a valid XPath expression.", 'SyntaxError');
    }
    function conversionError() {
      return new DOMException('Type conversion failed while evaluating the expression.', 'SyntaxError');
    }

    // ---- the lexer: an array of {k: 'name' | 'num' | 'str' | 'op' | 'end', v, prefix, local}
    function isNameStart(c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c === '_' || c >= '\u0080'; }
    function isNameChar(c) { return isNameStart(c) || (c >= '0' && c <= '9') || c === '-' || c === '.'; }
    function isDigit(c) { return c >= '0' && c <= '9'; }
    function lex(src) {
      var toks = [], i = 0, n = src.length, c, d, j;
      while (true) {
        while (i < n && (src[i] === ' ' || src[i] === '\t' || src[i] === '\n' || src[i] === '\r')) i++;
        if (i >= n) break;
        c = src[i];
        d = i + 1 < n ? src[i + 1] : '';
        if (c === '"' || c === "'") {
          j = src.indexOf(c, i + 1);
          if (j < 0) throw syntaxError(src);
          toks.push({ k: 'str', v: src.slice(i + 1, j) });
          i = j + 1;
        } else if (isDigit(c) || (c === '.' && isDigit(d))) {
          j = i;
          while (j < n && isDigit(src[j])) j++;
          if (j < n && src[j] === '.') { j++; while (j < n && isDigit(src[j])) j++; }
          toks.push({ k: 'num', v: parseFloat(src.slice(i, j)) });
          i = j;
        } else if (c === '.' && d === '.') { toks.push({ k: 'op', v: '..' }); i += 2; }
        else if (c === '/' && d === '/') { toks.push({ k: 'op', v: '//' }); i += 2; }
        else if (c === '!' && d === '=') { toks.push({ k: 'op', v: '!=' }); i += 2; }
        else if ((c === '<' || c === '>') && d === '=') { toks.push({ k: 'op', v: c + '=' }); i += 2; }
        else if (c === ':' && d === ':') { toks.push({ k: 'op', v: '::' }); i += 2; }
        else if ('/.@*[](),=<>|'.indexOf(c) >= 0) { toks.push({ k: 'op', v: c }); i++; }
        else if (isNameStart(c)) {
          j = i + 1;
          while (j < n && isNameChar(src[j])) j++;
          var first = src.slice(i, j), prefix = null, local = first;
          if (j < n && src[j] === ':' && !(j + 1 < n && src[j + 1] === ':')) {
            if (j + 1 < n && src[j + 1] === '*') { prefix = first; local = '*'; j += 2; }
            else if (j + 1 < n && isNameStart(src[j + 1])) {
              var e = j + 2;
              while (e < n && isNameChar(src[e])) e++;
              prefix = first; local = src.slice(j + 1, e); j = e;
            } else throw syntaxError(src);
          }
          toks.push({ k: 'name', v: src.slice(i, j), prefix: prefix, local: local });
          i = j;
        } else throw syntaxError(src);
      }
      toks.push({ k: 'end', v: '' });
      return toks;
    }

    // ---- namespace prefixes
    function lookupPrefix(node, prefix) {
      var n = node, at, i;
      if (prefix === 'xml') return XML_NS;
      if (prefix === 'xmlns') return XMLNS_NS;
      if (n && n.nodeType === 2) n = n.ownerElement;
      while (n && n.nodeType === 1) {
        if ((n.prefix || null) === prefix && n.namespaceURI) return n.namespaceURI;
        at = n.attributes;
        for (i = 0; i < at.length; i++) {
          if (at[i].namespaceURI === XMLNS_NS && ((prefix === null && at[i].name === 'xmlns') || at[i].localName === prefix && at[i].prefix === 'xmlns')) {
            return at[i].value || null;
          }
        }
        n = n.parentNode;
      }
      return null;
    }
    function resolvePrefix(resolver, prefix) {
      var uri;
      if (resolver === null || resolver === undefined) return null;
      if (typeof resolver === 'function') uri = resolver(prefix);
      else if (typeof resolver.lookupNamespaceURI === 'function') uri = resolver.lookupNamespaceURI(prefix);
      else if (resolver instanceof g.Node) uri = lookupPrefix(resolver, prefix);
      else if (typeof resolver === 'object') return null;
      else return null;
      return uri === null || uri === undefined || uri === '' ? null : String(uri);
    }

    // Whether the value of e may be a number (a predicate with a number is a position).
    function numeric(e) {
      switch (e.t) {
        case 'num': return true;
        case 'group': return numeric(e.e);
        case 'fn': return e.name === 'position' || e.name === 'last' || e.name === 'count' || e.name === 'number' || e.name === 'string-length';
        default: return false;
      }
    }
    // Whether e calls position() or last() for the context it is evaluated in.
    function usesPosition(e) {
      var i;
      switch (e.t) {
        case 'group': return usesPosition(e.e);
        case 'filter': return usesPosition(e.e);
        case 'or': case 'and': case 'cmp': return usesPosition(e.a) || usesPosition(e.b);
        case 'union':
          for (i = 0; i < e.list.length; i++) if (usesPosition(e.list[i])) return true;
          return false;
        case 'fn':
          if (e.name === 'position' || e.name === 'last') return true;
          for (i = 0; i < e.args.length; i++) if (usesPosition(e.args[i])) return true;
          return false;
        case 'path': return !!e.filter && usesPosition(e.filter);
        default: return false;
      }
    }
    function positional(e) { return numeric(e) || usesPosition(e); }
    // //name is descendant-or-self::node()/child::name; when no predicate is positional it is the one step descendant::name.
    function fuse(steps) {
      var out = [], i, k, a, b, ok;
      for (i = 0; i < steps.length; i++) {
        a = steps[i];
        b = steps[i + 1];
        if (b && a.axis === 'descendant-or-self' && a.test.k === 'node' && !a.preds.length && b.axis === 'child') {
          ok = true;
          for (k = 0; k < b.preds.length; k++) if (positional(b.preds[k])) ok = false;
          if (ok) { out.push({ axis: 'descendant', test: b.test, preds: b.preds }); i++; continue; }
        }
        out.push(a);
      }
      return out;
    }

    // ---- the parser: the syntax tree
    function parse(src, resolver) {
      var toks = lex(src), pos = 0;
      function peek(o) { return toks[pos + (o || 0)]; }
      function isOp(t, v) { return t.k === 'op' && t.v === v; }
      function eat(v) {
        if (isOp(peek(), v)) { pos++; return true; }
        return false;
      }
      function expect(v) { if (!eat(v)) throw syntaxError(src); }
      function nsUri(prefix) {
        var uri = resolvePrefix(resolver, prefix);
        if (uri === null) throw new DOMException("The string '" + src + "' contains unresolvable namespaces.", 'NamespaceError');
        return uri;
      }
      function parseOr() {
        var a = parseAnd();
        while (peek().k === 'name' && peek().v === 'or') { pos++; a = { t: 'or', a: a, b: parseAnd() }; }
        return a;
      }
      function parseAnd() {
        var a = parseEq();
        while (peek().k === 'name' && peek().v === 'and') { pos++; a = { t: 'and', a: a, b: parseEq() }; }
        return a;
      }
      function parseEq() {
        var a = parseRel(), t;
        while ((t = peek()).k === 'op' && (t.v === '=' || t.v === '!=')) { pos++; a = { t: 'cmp', op: t.v, a: a, b: parseRel() }; }
        return a;
      }
      function parseRel() {
        var a = parseUnion(), t;
        while ((t = peek()).k === 'op' && (t.v === '<' || t.v === '>' || t.v === '<=' || t.v === '>=')) {
          pos++; a = { t: 'cmp', op: t.v, a: a, b: parseUnion() };
        }
        return a;
      }
      function parseUnion() {
        var list = [parsePath()];
        while (eat('|')) list.push(parsePath());
        return list.length === 1 ? list[0] : { t: 'union', list: list };
      }
      function startsStep(t) {
        return t.k === 'name' || (t.k === 'op' && (t.v === '*' || t.v === '@' || t.v === '.' || t.v === '..'));
      }
      function dosStep() { return { axis: 'descendant-or-self', test: { k: 'node' }, preds: [] }; }
      function parseSteps(steps) {
        steps.push(parseStep());
        while (true) {
          if (eat('/')) steps.push(parseStep());
          else if (eat('//')) { steps.push(dosStep()); steps.push(parseStep()); }
          else break;
        }
      }
      function parsePath() {
        var t = peek(), steps = [], filter = null;
        if (isOp(t, '/')) {
          pos++;
          if (startsStep(peek())) parseSteps(steps);
          return { t: 'path', abs: true, filter: null, steps: fuse(steps) };
        }
        if (isOp(t, '//')) {
          pos++;
          steps.push(dosStep());
          parseSteps(steps);
          return { t: 'path', abs: true, filter: null, steps: fuse(steps) };
        }
        if (t.k === 'str' || t.k === 'num' || isOp(t, '(') || (t.k === 'name' && isOp(peek(1), '(') && !NODE_TYPES.hasOwnProperty(t.v))) {
          filter = parsePrimary();
          var preds = parsePreds();
          if (preds.length) filter = { t: 'filter', e: filter, preds: preds };
          if (eat('/')) parseSteps(steps);
          else if (eat('//')) { steps.push(dosStep()); parseSteps(steps); }
          return steps.length ? { t: 'path', abs: false, filter: filter, steps: fuse(steps) } : filter;
        }
        if (!startsStep(t)) throw syntaxError(src);
        parseSteps(steps);
        return { t: 'path', abs: false, filter: null, steps: fuse(steps) };
      }
      function parsePrimary() {
        var t = peek(), args, spec, e;
        if (t.k === 'str') { pos++; return { t: 'str', v: t.v }; }
        if (t.k === 'num') { pos++; return { t: 'num', v: t.v }; }
        if (eat('(')) { e = parseOr(); expect(')'); return { t: 'group', e: e }; }
        if (t.k === 'name' && t.prefix === null && FUNCTIONS.hasOwnProperty(t.v)) {
          pos += 2;
          args = [];
          if (!eat(')')) {
            do { args.push(parseOr()); } while (eat(','));
            expect(')');
          }
          spec = FUNCTIONS[t.v];
          if (args.length < spec[0] || (spec[1] >= 0 && args.length > spec[1])) throw syntaxError(src);
          return { t: 'fn', name: t.v, args: args };
        }
        throw syntaxError(src);
      }
      function parsePreds() {
        var preds = [];
        while (eat('[')) { preds.push(parseOr()); expect(']'); }
        return preds;
      }
      function parseStep() {
        var t = peek(), axis = 'child', test;
        if (eat('.')) return { axis: 'self', test: { k: 'node' }, preds: [] };
        if (eat('..')) return { axis: 'parent', test: { k: 'node' }, preds: [] };
        if (eat('@')) axis = 'attribute';
        else if (t.k === 'name' && isOp(peek(1), '::')) {
          if (t.prefix !== null || !AXES.hasOwnProperty(t.v)) throw syntaxError(src);
          axis = t.v;
          pos += 2;
        }
        test = parseTest();
        return { axis: axis, test: test, preds: parsePreds() };
      }
      function parseTest() {
        var t = peek(), kind, target = null;
        if (eat('*')) return { k: 'any' };
        if (t.k !== 'name') throw syntaxError(src);
        if (isOp(peek(1), '(')) {
          if (t.prefix !== null || !NODE_TYPES.hasOwnProperty(t.v)) throw syntaxError(src);
          kind = NODE_TYPES[t.v];
          pos += 2;
          if (kind === 'pi' && peek().k === 'str') { target = peek().v; pos++; }
          expect(')');
          return { k: kind, target: target };
        }
        pos++;
        if (t.prefix === null) return { k: 'name', uri: null, local: t.local, lower: t.local.toLowerCase() };
        if (t.local === '*') return { k: 'nsany', uri: nsUri(t.prefix) };
        return { k: 'name', uri: nsUri(t.prefix), local: t.local, lower: t.local };
      }
      var tree = parseOr();
      if (peek().k !== 'end') throw syntaxError(src);
      return tree;
    }

    // ---- the data model
    function parentOf(n) { return n.nodeType === 2 ? n.ownerElement : n.parentNode; }
    function rootOf(n) {
      var p;
      while ((p = parentOf(n)) !== null && p !== undefined) n = p;
      return n;
    }
    function childrenOf(n, out) {
      var t = n.nodeType, kids, i, c;
      if (t !== 1 && t !== 9 && t !== 11) return;
      kids = n.childNodes;
      for (i = 0; i < kids.length; i++) {
        c = kids[i];
        if (c.nodeType !== 10) out.push(c);
      }
    }
    // The node after n in document order inside the tree under root (the doctype is not a node of the XPath data model).
    // The walk follows the links of the tree: an array used as a stack is slow to pop in this engine.
    function firstKid(n) {
      var c = n.nodeType === 1 || n.nodeType === 9 || n.nodeType === 11 ? n.firstChild : null;
      while (c && c.nodeType === 10) c = c.nextSibling;
      return c;
    }
    function nextInOrder(n, root) {
      var c = firstKid(n), s;
      if (c) return c;
      while (n !== root) {
        s = n.nextSibling;
        while (s && s.nodeType === 10) s = s.nextSibling;
        if (s) return s;
        n = n.parentNode;
        if (!n) return null;
      }
      return null;
    }
    function descendants(n, out, self) {
      var cur;
      if (self) out.push(n);
      for (cur = nextInOrder(n, n); cur; cur = nextInOrder(cur, n)) out.push(cur);
    }
    function axisNodes(axis, n) {
      var out = [], at, i, p;
      switch (axis) {
        case 'child': childrenOf(n, out); break;
        case 'self': out.push(n); break;
        case 'parent': p = parentOf(n); if (p !== null && p !== undefined) out.push(p); break;
        case 'attribute':
          if (n.nodeType === 1) { at = n.attributes; for (i = 0; i < at.length; i++) out.push(at[i]); }
          break;
        case 'descendant': descendants(n, out, false); break;
        default: descendants(n, out, true); break;
      }
      return out;
    }
    function stringValue(n) {
      var t = n.nodeType;
      if (t === 9) return n.documentElement ? n.documentElement.textContent : '';
      if (t === 1 || t === 11) return n.textContent;
      if (t === 2) return n.value;
      return n.nodeValue === null || n.nodeValue === undefined ? '' : String(n.nodeValue);
    }
    function isHtmlDocument(node) {
      var doc = node.nodeType === 9 ? node : node.ownerDocument;
      return !!doc && doc.contentType === 'text/html';
    }
    function matches(test, axis, n, html) {
      var t = n.nodeType, principal = axis === 'attribute' ? 2 : 1, ns;
      switch (test.k) {
        case 'node': return true;
        case 'text': return t === 3 || t === 4;
        case 'comment': return t === 8;
        case 'pi': return t === 7 && (test.target === null || n.target === test.target);
        case 'any': return t === principal;
        case 'nsany': return t === principal && (n.namespaceURI || null) === test.uri;
        default:
          if (t !== principal) return false;
          ns = n.namespaceURI || null;
          if (test.uri !== null) return ns === test.uri && n.localName === test.local;
          if (t === 1 && html) return ns === HTML_NS && n.localName === test.lower;
          return ns === null && n.localName === test.local;
      }
    }

    // ---- document order: the position of each node of one tree (an element, then its attributes, then its children)
    function orderMap(shared, root) {
      var map, n = 0, cur, at, i;
      if (shared.orderRoot === root) return shared.order;
      map = new Map();
      for (cur = root; cur; cur = nextInOrder(cur, root)) {
        map.set(cur, n++);
        if (cur.nodeType === 1) {
          at = cur.attributes;
          for (i = 0; i < at.length; i++) map.set(at[i], n++);
        }
      }
      shared.orderRoot = root;
      shared.order = map;
      return map;
    }
    function unique(list, shared) {
      var seen = new Set(), out = [], i, map, ia, ib;
      for (i = 0; i < list.length; i++) {
        if (!seen.has(list[i])) { seen.add(list[i]); out.push(list[i]); }
      }
      if (out.length > 1) {
        map = orderMap(shared, rootOf(out[0]));
        out.sort(function (a, b) {
          ia = map.has(a) ? map.get(a) : Infinity;
          ib = map.has(b) ? map.get(b) : Infinity;
          return ia < ib ? -1 : (ia > ib ? 1 : 0);
        });
      }
      return out;
    }

    // ---- conversions
    function toStr(v) {
      var s;
      if (typeof v === 'string') return v;
      if (Array.isArray(v)) return v.length ? stringValue(v[0]) : '';
      if (typeof v === 'boolean') return v ? 'true' : 'false';
      if (v !== v) return 'NaN';
      if (v === Infinity) return 'Infinity';
      if (v === -Infinity) return '-Infinity';
      if (v === 0) return '0';
      s = String(v);
      if (s.indexOf('e') >= 0) s = Math.abs(v) < 1 ? v.toFixed(20).replace(/0+$/, '') : v.toFixed(0);
      return s;
    }
    function toNum(v) {
      var s;
      if (typeof v === 'number') return v;
      if (typeof v === 'boolean') return v ? 1 : 0;
      s = toStr(v).replace(/^[ \t\r\n]+|[ \t\r\n]+$/g, '');
      return /^-?([0-9]+(\.[0-9]*)?|\.[0-9]+)$/.test(s) ? parseFloat(s) : NaN;
    }
    function toBool(v) {
      if (typeof v === 'boolean') return v;
      if (typeof v === 'number') return v !== 0 && v === v;
      if (typeof v === 'string') return v.length > 0;
      return v.length > 0;
    }
    function compareAtoms(op, a, b) {
      switch (op) {
        case '=': return a === b;
        case '!=': return a !== b;
        case '<': return a < b;
        case '>': return a > b;
        case '<=': return a <= b;
        default: return a >= b;
      }
    }
    function compare(op, a, b) {
      var eq = op === '=' || op === '!=', i, j, as = Array.isArray(a), bs = Array.isArray(b);
      if (as && bs) {
        for (i = 0; i < a.length; i++) {
          for (j = 0; j < b.length; j++) {
            if (eq ? compareAtoms(op, stringValue(a[i]), stringValue(b[j])) : compareAtoms(op, toNum(stringValue(a[i])), toNum(stringValue(b[j])))) return true;
          }
        }
        return false;
      }
      if (as || bs) {
        var set = as ? a : b, other = as ? b : a, flip = !as;
        if (typeof other === 'boolean') return flip ? compareAtoms(op, other, toBool(set)) : compareAtoms(op, toBool(set), other);
        for (i = 0; i < set.length; i++) {
          var x = eq && typeof other === 'string' ? stringValue(set[i]) : toNum(stringValue(set[i]));
          var y = eq && typeof other === 'string' ? other : toNum(other);
          if (flip ? compareAtoms(op, y, x) : compareAtoms(op, x, y)) return true;
        }
        return false;
      }
      if (eq) {
        if (typeof a === 'boolean' || typeof b === 'boolean') return compareAtoms(op, toBool(a), toBool(b));
        if (typeof a === 'number' || typeof b === 'number') return compareAtoms(op, toNum(a), toNum(b));
        return compareAtoms(op, toStr(a), toStr(b));
      }
      return compareAtoms(op, toNum(a), toNum(b));
    }

    // ---- evaluation
    function applyPreds(list, preds, shared) {
      var k, i, out, v;
      for (k = 0; k < preds.length; k++) {
        out = [];
        for (i = 0; i < list.length; i++) {
          v = evalExpr(preds[k], { node: list[i], pos: i + 1, size: list.length, shared: shared });
          if (typeof v === 'number' ? v === i + 1 : toBool(v)) out.push(list[i]);
        }
        list = out;
      }
      return list;
    }
    function evalStep(step, contexts, shared) {
      var out = [], i, j, cand, list;
      for (i = 0; i < contexts.length; i++) {
        cand = axisNodes(step.axis, contexts[i]);
        list = [];
        for (j = 0; j < cand.length; j++) {
          if (matches(step.test, step.axis, cand[j], shared.html)) list.push(cand[j]);
        }
        if (step.preds.length) list = applyPreds(list, step.preds, shared);
        for (j = 0; j < list.length; j++) out.push(list[j]);
      }
      return contexts.length > 1 ? unique(out, shared) : out;
    }
    function nodeSetArg(v) {
      if (!Array.isArray(v)) throw conversionError();
      return v;
    }
    function evalFunction(e, ctx) {
      var a = e.args, s, set;
      function arg(i) { return evalExpr(a[i], ctx); }
      switch (e.name) {
        case 'not': return !toBool(arg(0));
        case 'true': return true;
        case 'false': return false;
        case 'boolean': return toBool(arg(0));
        case 'number': return a.length ? toNum(arg(0)) : toNum([ctx.node]);
        case 'string': return a.length ? toStr(arg(0)) : stringValue(ctx.node);
        case 'string-length': return (a.length ? toStr(arg(0)) : stringValue(ctx.node)).length;
        case 'normalize-space':
          s = a.length ? toStr(arg(0)) : stringValue(ctx.node);
          return s.replace(/[ \t\r\n]+/g, ' ').replace(/^ | $/g, '');
        case 'contains': return toStr(arg(0)).indexOf(toStr(arg(1))) >= 0;
        case 'starts-with': return toStr(arg(0)).indexOf(toStr(arg(1))) === 0;
        case 'concat': return a.map(function (x) { return toStr(evalExpr(x, ctx)); }).join('');
        case 'count': return nodeSetArg(arg(0)).length;
        case 'position': return ctx.pos;
        case 'last': return ctx.size;
        default:
          set = a.length ? nodeSetArg(arg(0)) : [ctx.node];
          if (!set.length) return '';
          s = set[0];
          if (e.name === 'local-name') return s.nodeType === 7 ? s.target : (s.nodeType === 1 || s.nodeType === 2 ? s.localName : '');
          if (s.nodeType === 7) return s.target;
          if (s.nodeType === 1) return ctx.shared.html && s.namespaceURI === HTML_NS ? s.nodeName.toLowerCase() : s.nodeName;
          return s.nodeType === 2 ? s.name : '';
      }
    }
    function evalExpr(e, ctx) {
      var v, i, list;
      switch (e.t) {
        case 'num': case 'str': return e.v;
        case 'group': return evalExpr(e.e, ctx);
        case 'or': return toBool(evalExpr(e.a, ctx)) || toBool(evalExpr(e.b, ctx));
        case 'and': return toBool(evalExpr(e.a, ctx)) && toBool(evalExpr(e.b, ctx));
        case 'cmp': return compare(e.op, evalExpr(e.a, ctx), evalExpr(e.b, ctx));
        case 'fn': return evalFunction(e, ctx);
        case 'union':
          list = [];
          for (i = 0; i < e.list.length; i++) {
            v = evalExpr(e.list[i], ctx);
            if (!Array.isArray(v)) throw conversionError();
            list = list.concat(v);
          }
          return unique(list, ctx.shared);
        case 'filter':
          v = evalExpr(e.e, ctx);
          if (!Array.isArray(v)) throw conversionError();
          return applyPreds(unique(v, ctx.shared), e.preds, ctx.shared);
        default:
          if (e.filter) {
            list = evalExpr(e.filter, ctx);
            if (!Array.isArray(list)) throw conversionError();
          } else if (e.abs) list = [rootOf(ctx.node)];
          else list = [ctx.node];
          for (i = 0; i < e.steps.length; i++) list = evalStep(e.steps[i], list, ctx.shared);
          return list;
      }
    }

    // ---- XPathResult
    var TYPE_NAMES = ['ANY_TYPE', 'NUMBER_TYPE', 'STRING_TYPE', 'BOOLEAN_TYPE', 'UNORDERED_NODE_ITERATOR_TYPE', 'ORDERED_NODE_ITERATOR_TYPE',
      'UNORDERED_NODE_SNAPSHOT_TYPE', 'ORDERED_NODE_SNAPSHOT_TYPE', 'ANY_UNORDERED_NODE_TYPE', 'FIRST_ORDERED_NODE_TYPE'];
    var live = [];
    function unwatch(r) {
      var i = live.indexOf(r);
      if (i >= 0) live.splice(i, 1);
      if (r._o) { MUTATION_OBSERVER_DISCONNECT(r._o); r._o = null; }
    }
    function watch(r, root) {
      var o;
      if (!SAFE_MUTATION_OBSERVER) return;
      try {
        o = new SAFE_MUTATION_OBSERVER(function () {});
        MUTATION_OBSERVER_OBSERVE(o, root, { childList: true, subtree: true, attributes: true, characterData: true });
      } catch (e) { return; }
      r._o = o;
      live.push(r);
      // An iterator nobody reads to its end must not keep an observer for ever: the oldest ones stop being watched.
      if (live.length > 256) unwatch(live[0]);
    }
    function stale(r) {
      if (r._bad) return true;
      if (r._o && MUTATION_OBSERVER_TAKE_RECORDS(r._o).length) { r._bad = true; unwatch(r); return true; }
      return false;
    }
    function notA(what) { return new TypeError('The result type is not ' + what + '.'); }
    class XPathResult {
      constructor(key = undefined, type, value, root) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        hidden(this, '_t', type);
        hidden(this, '_v', value);
        hidden(this, '_i', 0);
        hidden(this, '_o', null);
        hidden(this, '_bad', false);
        if ((type === 4 || type === 5) && value.length) watch(this, root);
      }
      get resultType() { return this._t; }
      get numberValue() { if (this._t !== 1) throw notA('a number'); return this._v; }
      get stringValue() { if (this._t !== 2) throw notA('a string'); return this._v; }
      get booleanValue() { if (this._t !== 3) throw notA('a boolean'); return this._v; }
      get singleNodeValue() {
        if (this._t !== 8 && this._t !== 9) throw notA('a single node');
        return this._v.length ? this._v[0] : null;
      }
      get invalidIteratorState() { return (this._t === 4 || this._t === 5) && stale(this); }
      get snapshotLength() { if (this._t !== 6 && this._t !== 7) throw notA('a snapshot'); return this._v.length; }
      iterateNext() {
        if (this._t !== 4 && this._t !== 5) throw notA('an iterator');
        if (stale(this)) throw new DOMException('The document has mutated since the result was returned.', 'InvalidStateError');
        if (this._i >= this._v.length) { unwatch(this); return null; }
        return this._v[this._i++];
      }
      snapshotItem(index) {
        if (this._t !== 6 && this._t !== 7) throw notA('a snapshot');
        index = Number(index);
        return index >= 0 && index < this._v.length && index === Math.floor(index) ? this._v[index] : null;
      }
    }
    tag(XPathResult, 'XPathResult');
    TYPE_NAMES.forEach(function (name, index) {
      var d = { value: index, writable: false, configurable: false, enumerable: true };
      OBJECT_DEFINE_PROPERTY(XPathResult, name, d);
      OBJECT_DEFINE_PROPERTY(XPathResult.prototype, name, d);
    });
    function makeResult(value, type, contextNode) {
      var isSet = Array.isArray(value);
      if (type === 0) type = isSet ? 4 : (typeof value === 'number' ? 1 : (typeof value === 'string' ? 2 : 3));
      if (type === 1) value = toNum(value);
      else if (type === 2) value = toStr(value);
      else if (type === 3) value = toBool(value);
      else if (type >= 4 && type <= 9) {
        if (!isSet) throw new TypeError('The result is not a node set, and therefore cannot be converted to the desired type.');
      } else throw new DOMException('The type provided (' + type + ') is not supported.', 'NotSupportedError');
      return new XPathResult(KEY, type, value, rootOf(contextNode));
    }

    // ---- XPathExpression, XPathEvaluator and the Document methods
    function checkNode(node, what) {
      if (!(node instanceof g.Node)) throw new TypeError("Failed to execute 'evaluate' on '" + what + "': parameter is not of type 'Node'.");
    }
    function run(tree, contextNode, type) {
      var shared = { html: isHtmlDocument(contextNode), orderRoot: null, order: null };
      var value = evalExpr(tree, { node: contextNode, pos: 1, size: 1, shared: shared });
      return makeResult(value, type, contextNode);
    }
    function typeArg(type) {
      type = type === undefined ? 0 : Number(type) | 0;
      return type;
    }
    class XPathExpression {
      constructor(key = undefined, tree) {
        if (key !== KEY) throw new TypeError('Illegal constructor');
        hidden(this, '_tree', tree);
      }
      evaluate(contextNode, type = undefined, result) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'evaluate' on 'XPathExpression': 1 argument required, but only 0 present.");
        checkNode(contextNode, 'XPathExpression');
        return run(this._tree, contextNode, typeArg(type));
      }
    }
    tag(XPathExpression, 'XPathExpression');
    function createExpression(expression, resolver = undefined) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'createExpression': 1 argument required, but only 0 present.");
      return new XPathExpression(KEY, parse(String(expression), resolver));
    }
    function createNSResolver(node) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'createNSResolver': 1 argument required, but only 0 present.");
      return node;
    }
    function evaluate(expression, contextNode, resolver = undefined, type, result) {
      if (arguments.length < 2) throw new TypeError("Failed to execute 'evaluate': 2 arguments required, but only " + arguments.length + ' present.');
      checkNode(contextNode, 'Document');
      return run(parse(String(expression), resolver), contextNode, typeArg(type));
    }
    class XPathEvaluator {
      constructor() {}
    }
    tag(XPathEvaluator, 'XPathEvaluator');
    [XPathEvaluator.prototype, g.Document.prototype].forEach(function (proto) {
      def(proto, 'createExpression', createExpression);
      def(proto, 'createNSResolver', createNSResolver);
      def(proto, 'evaluate', evaluate);
    });
    def(g, 'XPathResult', XPathResult);
    def(g, 'XPathExpression', XPathExpression);
    def(g, 'XPathEvaluator', XPathEvaluator);
  })();
