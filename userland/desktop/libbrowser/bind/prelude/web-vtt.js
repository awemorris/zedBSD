// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- WebVTT: a file's text read into cues (each one's text, times and settings).  These only read; text-track.js makes the cues.
  // The lines of a file: NUL read as U+FFFD, and CR LF, CR and LF ending a line.
  function vttLines(text) {
    var lines = nodeArray(), from = 0, at, ch, line = '', length = text.length;
    for (at = 0; at < length; at++) {
      ch = text[at];
      if (ch !== '\r' && ch !== '\n' && ch !== '\0') continue;
      line += STRING_SLICE(text, from, at);
      from = at + 1;
      if (ch === '\0') {
        line += '\ufffd';
        continue;
      }
      if (ch === '\r' && text[at + 1] === '\n') {
        at++;
        from = at + 1;
      }
      lines[lines.length] = line;
      line = '';
    }
    line += STRING_SLICE(text, from);
    if (line !== '') lines[lines.length] = line;
    return lines;
  }
  function vttIsSpace(ch) { return ch === ' ' || ch === '\t' || ch === '\f'; }
  function vttArrowLine(line) { return STRING_INDEX_OF(line, '-->') >= 0; }
  // The times of a timing line and what comes after them (its settings), or null for a line that is not one.
  function vttTimings(line) {
    var at = 0, start, end;
    function skip() {
      while (at < line.length && vttIsSpace(line[at])) at++;
    }
    function time() {
      var word = REGEXP_EXEC(/^[0-9:.]*/, STRING_SLICE(line, at))[0];
      at += word.length;
      return cueTime(word);
    }
    skip();
    start = time();
    if (start === null) return null;
    skip();
    if (STRING_SLICE(line, at, at + 3) !== '-->') return null;
    at += 3;
    skip();
    end = time();
    if (end === null) return null;
    return { __proto__: null, start: start, end: end, settings: STRING_SLICE(line, at) };
  }
  // A percentage of 0 to 100 (digits, optionally a dot and digits, and '%'), or null.
  function vttPercentage(text) {
    var value;
    if (REGEXP_EXEC(/^\d+(\.\d+)?%$/, text) === null) return null;
    value = +STRING_SLICE(text, 0, -1);
    return value > 100 ? null : value;
  }
  // One setting of a cue's timing line, set in the cue; a value that is not one leaves the cue as it was.
  function vttSetting(cue, name, value) {
    var comma = STRING_INDEX_OF(value, ','), first = comma < 0 ? value : STRING_SLICE(value, 0, comma),
        second = comma < 0 ? null : STRING_SLICE(value, comma + 1), number;
    if (name === 'vertical') {
      if (value === 'rl' || value === 'lr') cue.vertical = value;
    } else if (name === 'line') {
      if (second !== null && second !== 'start' && second !== 'center' && second !== 'end') return;
      number = vttPercentage(first);
      if (number !== null) {
        cue.line = number;
        cue.snap = false;
      } else if (REGEXP_EXEC(/^-?\d+(\.\d+)?$/, first) !== null) {
        cue.line = +first;
        cue.snap = true;
      }
    } else if (name === 'position') {
      if (second !== null && second !== 'line-left' && second !== 'center' && second !== 'line-right') return;
      number = vttPercentage(first);
      if (number !== null) cue.position = number;
    } else if (name === 'size') {
      number = vttPercentage(value);
      if (number !== null) cue.size = number;
    } else if (name === 'align') {
      if (value === 'start' || value === 'center' || value === 'end' || value === 'left' || value === 'right') cue.align = value;
    }
  }
  // The settings of a timing line: words split by spaces, each a name, ':' and a value.
  function vttSettings(cue, text) {
    var at = 0, word, colon;
    while (at < text.length) {
      while (at < text.length && vttIsSpace(text[at])) at++;
      word = REGEXP_EXEC(/^[^ \t\f]*/, STRING_SLICE(text, at))[0];
      at += word.length;
      colon = STRING_INDEX_OF(word, ':');
      if (colon <= 0 || colon === word.length - 1) continue;
      vttSetting(cue, STRING_SLICE(word, 0, colon), STRING_SLICE(word, colon + 1));
    }
  }
  // The cues of a WebVTT file's text, or null when it is not one.  A block ends at an empty line or at the next timing line; the one
  // line before a timing line in its block is the cue's id, and the lines after it are its text.
  function vttParse(text) {
    var lines = vttLines(text), cues = nodeArray(), i = 1, before, id, timing, words, first, cue;
    if (lines.length === 0) return null;
    first = lines[0];
    if (first !== 'WEBVTT' && !(STRING_SLICE(first, 0, 6) === 'WEBVTT' && (first[6] === ' ' || first[6] === '\t'))) return null;
    while (i < lines.length) {
      if (lines[i] === '') {
        i++;
        continue;
      }
      before = 0;
      id = '';
      while (i < lines.length && lines[i] !== '' && !vttArrowLine(lines[i])) {
        id = before === 0 ? lines[i] : '';
        before++;
        i++;
      }
      if (i >= lines.length || lines[i] === '') continue;
      timing = vttTimings(lines[i]);
      i++;
      words = null;
      while (i < lines.length && lines[i] !== '' && !vttArrowLine(lines[i])) {
        words = words === null ? lines[i] : words + '\n' + lines[i];
        i++;
      }
      if (timing === null) continue;
      cue = { __proto__: null, id: id, start: timing.start, end: timing.end, text: words === null ? '' : words,
        vertical: '', snap: true, line: 'auto', position: 'auto', size: 100, align: 'center' };
      vttSettings(cue, timing.settings);
      cues[cues.length] = cue;
    }
    return cues;
  }
