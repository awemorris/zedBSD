// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Intl (the locale, the date and number formats, the plural rules and the relative time formats over the data of the languages in bind/intl/; the collator and the segmenter over the engine's Unicode tables)
  if (!g.Intl) {
    (function () {
      var Intl_ = {};
      var DATE = Date, DATE_NOW = Date.now, DATE_VALUE = UNCURRY(Date.prototype.getTime), DATE_ZONE_OFFSET = UNCURRY(Date.prototype.getTimezoneOffset);
      var MATH_FLOOR = Math.floor, MATH_ABS = Math.abs, DATE_UTC = Date.UTC, OBJECT_KEYS = Object.keys;
      var DTF_STATE = new SAFE_WEAK_MAP();

      // ---- The locale data of a language (an object the engine evaluates from its file the first time; undefined for a language that has none)
      var DATA = OBJECT_CREATE(null);
      function languageData(language) {
        if (!(language in DATA)) DATA[language] = native.intlData(language);
        return DATA[language];
      }

      // The parts of each Intl.Locale.
      var LOCALE_STATE = new SAFE_WEAK_MAP();

      // ---- Language tags
      var RE_SUBTAG = /^[a-z0-9]{1,8}$/, RE_LANGUAGE = /^[a-z]{2,3}$|^[a-z]{5,8}$/, RE_SCRIPT = /^[a-z]{4}$/;
      var RE_REGION = /^[a-z]{2}$|^[0-9]{3}$/, RE_VARIANT = /^[a-z0-9]{5,8}$|^[0-9][a-z0-9]{3}$/;
      function invalidTag(tag) { return new RangeError('Invalid language tag: ' + tag); }
      function isDigit(c) { return c >= '0' && c <= '9'; }
      // The subtags of a Unicode extension (-u-): the attributes, then the keywords in the order of their keys (the first of a key only, "true" left out).
      function canonicalizeUnicode(subtags) {
        var attributes = [], keywords = [], keys = [], i = 0, k, out = [];
        while (i < subtags.length && subtags[i].length > 2) attributes.push(subtags[i++]);
        while (i < subtags.length) {
          k = [subtags[i++]];
          while (i < subtags.length && subtags[i].length > 2) k.push(subtags[i++]);
          if (keys.indexOf(k[0]) < 0) { keys.push(k[0]); keywords.push(k); }
        }
        keywords.sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; });
        attributes.sort();
        keywords.forEach(function (w) {
          out.push(w[0]);
          if (!(w.length === 2 && w[1] === 'true')) for (var j = 1; j < w.length; j++) out.push(w[j]);
        });
        return attributes.concat(out);
      }
      function canonicalizeTag(tag) {
        var s = String(tag), parts = s.toLowerCase().split('-'), i = 1, j, out, variants = [], extensions = [], seen = [], single, subtags, priv = null;
        for (j = 0; j < parts.length; j++) if (!RE_SUBTAG.test(parts[j])) throw invalidTag(s);
        if (!RE_LANGUAGE.test(parts[0])) throw invalidTag(s);
        out = [parts[0]];
        if (i < parts.length && RE_SCRIPT.test(parts[i])) { out.push(parts[i].charAt(0).toUpperCase() + parts[i].slice(1)); i++; }
        if (i < parts.length && RE_REGION.test(parts[i])) { out.push(parts[i].toUpperCase()); i++; }
        while (i < parts.length && RE_VARIANT.test(parts[i])) {
          if (variants.indexOf(parts[i]) >= 0) throw invalidTag(s);
          variants.push(parts[i++]);
        }
        variants.sort();
        out = out.concat(variants);
        while (i < parts.length) {
          single = parts[i];
          if (single.length !== 1) throw invalidTag(s);
          i++;
          subtags = [];
          if (single === 'x') {
            while (i < parts.length) subtags.push(parts[i++]);
            if (subtags.length === 0) throw invalidTag(s);
            priv = subtags;
            break;
          }
          if (seen.indexOf(single) >= 0) throw invalidTag(s);
          seen.push(single);
          while (i < parts.length && parts[i].length > 1) subtags.push(parts[i++]);
          if (subtags.length === 0) throw invalidTag(s);
          if (single === 'u') subtags = canonicalizeUnicode(subtags);
          extensions.push([single, subtags]);
        }
        extensions.sort(function (a, b) { return a[0] < b[0] ? -1 : 1; });
        extensions.forEach(function (e) { out.push(e[0]); out = out.concat(e[1]); });
        if (priv) out = out.concat(['x'], priv);
        return out.join('-');
      }
      // The parts of a canonical tag the resolution reads: the language, the region and the keywords of the Unicode extension.
      function splitTag(tag) {
        var parts = tag.split('-'), i = 1, region = '', keys = {}, key = null;
        if (i < parts.length && parts[i].length === 4 && !isDigit(parts[i].charAt(0))) i++;
        if (i < parts.length && (parts[i].length === 2 || (parts[i].length === 3 && isDigit(parts[i].charAt(0))))) region = parts[i++];
        while (i < parts.length && parts[i] !== 'u' && parts[i] !== 'x') i++;
        if (parts[i] === 'u') {
          for (i++; i < parts.length && parts[i].length > 1; i++) {
            if (parts[i].length === 2) { key = parts[i]; keys[key] = ''; }
            else if (key !== null) keys[key] += (keys[key] === '' ? '' : '-') + parts[i];
          }
        }
        return { language: parts[0], region: region, keys: keys };
      }
      function canonicalizeLocaleList(locales) {
        var out = [], object, length, k, value, tag;
        if (locales === undefined) return out;
        if (typeof locales === 'string') return [canonicalizeTag(locales)];
        if (WEAK_MAP_GET(LOCALE_STATE, locales) !== undefined) return [canonicalizeTag(joinLocale(WEAK_MAP_GET(LOCALE_STATE, locales)))];
        if (locales === null) throw new TypeError('Cannot convert undefined or null to object');
        object = Object(locales);
        length = object.length;
        length = length === undefined ? 0 : Math.min(MATH_FLOOR(Number(length)) || 0, 4294967295);
        for (k = 0; k < length; k++) {
          if (!(k in object)) continue;
          value = object[k];
          if (WEAK_MAP_GET(LOCALE_STATE, value) !== undefined) value = joinLocale(WEAK_MAP_GET(LOCALE_STATE, value));
          if (typeof value !== 'string' && (typeof value !== 'object' || value === null)) throw new TypeError('A locale is given as a string or an object, and another value was given.');
          tag = canonicalizeTag(value);
          if (out.indexOf(tag) < 0) out.push(tag);
        }
        return out;
      }
      var defaultTagCache;
      function defaultTag() {
        var tag;
        if (defaultTagCache === undefined) {
          try { tag = canonicalizeTag(native.language()); } catch (e) { tag = 'en-US'; }
          if (!languageData(splitTag(tag).language)) tag = 'en-US';
          defaultTagCache = tag;
        }
        return defaultTagCache;
      }
      function supportedKeyword(key, value) {
        // A collator's numeric (kn; no value is true) and caseFirst (kf) keywords.
        if (key === 'kn') return value === '' || value === 'true' || value === 'false';
        if (key === 'kf') return value === 'upper' || value === 'lower' || value === 'false';
        return key === 'ca' ? value === 'gregory' : key === 'nu' ? value === 'latn' : key === 'hc' ? /^h(11|12|23|24)$/.test(value) : false;
      }
      // The first requested tag whose language has data (else the default's): its data, its language with the region when the language has a locale for it, and the keywords of its extension that apply.
      function resolveLocale(requested, relevant) {
        var info = null, data, i, keys = {}, fallback = false;
        for (i = 0; i < requested.length && info === null; i++) {
          info = splitTag(requested[i]);
          data = languageData(info.language);
          if (!data) info = null;
        }
        if (info === null) {
          fallback = true;
          info = splitTag(defaultTag());
          data = languageData(info.language);
        }
        relevant.forEach(function (k) {
          if (info.keys[k] !== undefined && supportedKeyword(k, info.keys[k])) keys[k] = info.keys[k];
        });
        return {
          data: data,
          base: info.language + (info.region !== '' && (' ' + data.regions + ' ').indexOf(' ' + info.region + ' ') >= 0 ? '-' + info.region : ''),
          keys: keys,
          fallback: fallback
        };
      }
      function toObject(value) {
        if (value === undefined || value === null) throw new TypeError('Cannot convert undefined or null to object');
        return Object(value);
      }
      function getOption(options, property, type, values, fallback, who) {
        var value = options[property];
        if (value === undefined) return fallback;
        if (type === 'boolean') value = !!value;
        else if (type === 'string') value = String(value);
        if (values && values.indexOf(value) < 0) throw new RangeError(value + ' is out of range for the ' + property + ' option of ' + who);
        return value;
      }
      function getNumberOption(options, property, minimum, maximum, fallback) {
        var value = options[property];
        if (value === undefined) return fallback;
        value = Number(value);
        if (value !== value || value < minimum || value > maximum) throw new RangeError(property + ' value is out of range.');
        return MATH_FLOOR(value);
      }
      function supportedLocalesOf(locales) {
        var requested = canonicalizeLocaleList(locales), options = arguments[1];
        if (options !== undefined) {
          options = toObject(options);
          getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', 'Intl');
        }
        return requested.filter(function (tag) { return !!languageData(splitTag(tag).language); });
      }

      // ---- Time zones
      var systemZone;
      // The zone Date follows: the system's IANA identifier, else one made from the offset (Etc/GMT-9 is UTC+9).
      function localZone() {
        if (systemZone === undefined) {
          var off = new DATE().getTimezoneOffset();
          systemZone = native.timeZone() || (off === 0 ? 'UTC' : off % 60 === 0 ? 'Etc/GMT' + (off > 0 ? '+' : '-') + Math.abs(off / 60) : 'UTC');
        }
        return systemZone;
      }
      var UTC_NAMES = ' utc etc/utc etc/gmt gmt etc/gmt+0 etc/gmt-0 etc/gmt0 gmt0 greenwich etc/greenwich uct etc/uct zulu etc/zulu universal etc/universal ';
      // The named zones (bind/intl-zones.inc, made from the C library's zone text), read the first time a zone is named.
      var zoneTable, zoneNames;
      function zoneData() {
        if (zoneTable === undefined) zoneTable = native.zoneData();
        return zoneTable;
      }
      // The zone a name stands for (any case): { id: the name as the table writes it, zone: the zone it is }, or undefined.
      function namedZone(name) {
        var table, i, keys;
        if (zoneNames === undefined) {
          table = zoneData();
          zoneNames = OBJECT_CREATE(null);
          keys = OBJECT_KEYS(table.zones);
          for (i = 0; i < keys.length; i++) zoneNames[keys[i].toLowerCase()] = { id: keys[i], zone: keys[i] };
          keys = OBJECT_KEYS(table.aliases);
          for (i = 0; i < keys.length; i++) zoneNames[keys[i].toLowerCase()] = { id: keys[i], zone: table.aliases[keys[i]] };
        }
        return zoneNames[name.toLowerCase()];
      }
      function pad2(n) { return n < 10 ? '0' + n : String(n); }
      // A time zone: kind (utc, local for the system's, etc for Etc/GMT+N, fixed for an offset, named for one of the table), its identifier as Intl says it, the zone of the table it is (local and named, when the table has it) and the offset in minutes east of UTC (not for local and named, which follow the date).
      function makeZone(timeZone) {
        var id, lower, m, hours, minutes, named;
        if (timeZone === undefined) {
          id = localZone();
          if (UTC_NAMES.indexOf(' ' + id.toLowerCase() + ' ') >= 0) return { kind: 'utc', id: 'UTC', offset: 0 };
          return localZoneState(id);
        }
        id = String(timeZone);
        lower = id.toLowerCase();
        if (lower.indexOf(' ') < 0 && UTC_NAMES.indexOf(' ' + lower + ' ') >= 0) return { kind: 'utc', id: 'UTC', offset: 0 };
        m = /^([+-])([0-9]{2})(?::?([0-9]{2}))?$/.exec(id);
        if (m) {
          hours = Number(m[2]);
          minutes = m[3] === undefined ? 0 : Number(m[3]);
          if (hours > 23 || minutes > 59) throw new RangeError('Invalid time zone specified: ' + id);
          return { kind: 'fixed', id: m[1] + m[2] + ':' + (m[3] === undefined ? '00' : m[3]), offset: (m[1] === '-' ? -1 : 1) * (hours * 60 + minutes) };
        }
        m = /^etc\/gmt([+-])(0|[1-9][0-9]?)$/.exec(lower);
        if (m) {
          hours = Number(m[2]);
          if (m[1] === '+' ? hours <= 12 : hours <= 14) return { kind: 'etc', id: 'Etc/GMT' + m[1] + m[2], offset: (m[1] === '+' ? -1 : 1) * hours * 60 };
        }
        if (lower === localZone().toLowerCase()) return localZoneState(localZone());
        named = namedZone(id);
        if (named !== undefined) return { kind: 'named', id: named.id, zone: named.zone, offset: 0 };
        throw new RangeError('Invalid time zone specified: ' + id);
      }
      function localZoneState(id) {
        var named = namedZone(id);
        return { kind: 'local', id: id, zone: named === undefined ? undefined : named.zone, offset: 0 };
      }
      function daysBefore(year, month) { return DATE_UTC(year, month - 1, 1) / 86400000; }
      // The day of the year (from 0) a start or end of a rule falls on.
      function ruleDay(year, rule) {
        var kind = rule[0], first = rule[1], start, day;
        if (kind === 2) return first;
        if (kind === 1) return first - 1 + (first >= 60 && daysBefore(year, 3) - daysBefore(year, 2) === 29 ? 1 : 0);
        start = daysBefore(year, first);
        day = 1 + (rule[3] - (((start + 4) % 7) + 7) % 7 + 7) % 7 + 7 * (rule[2] - 1);
        if (rule[2] === 5) while (day > daysBefore(year, first + 1) - start) day -= 7;
        return start - daysBefore(year, 1) + day - 1;
      }
      // The kind of local time [minutes east, dst] a last rule gives at an instant (seconds).
      function ruleKind(rule, s) {
        var year, start, end, dst;
        if (rule.length === 1) return [rule[0], 0];
        year = dateFields(s * 1000, rule[0]).year;
        start = (daysBefore(year, 1) + ruleDay(year, rule[2])) * 86400 + rule[2][4] - rule[0] * 60;
        end = (daysBefore(year, 1) + ruleDay(year, rule[3])) * 86400 + rule[3][4] - rule[1] * 60;
        dst = start < end ? s >= start && s < end : s >= start || s < end;
        return dst ? [rule[1], 1] : [rule[0], 0];
      }
      // The kind of local time [minutes east, dst] of a zone of the table at a time (milliseconds).
      function tableKind(name, t) {
        var zone = zoneData().zones[name], s = MATH_FLOOR(t / 1000), changes = zone.changes, low = 0, high = changes.length / 3, middle;
        if (s >= zone.from) return ruleKind(zone.rule, s);
        // The number of changes at or before the time.
        while (low < high) {
          middle = (low + high) >> 1;
          if (changes[middle * 3] <= s) low = middle + 1;
          else high = middle;
        }
        return low === 0 ? zone.first : [changes[low * 3 - 2], changes[low * 3 - 1]];
      }
      // The offset in minutes east of UTC and the daylight saving flag of a zone at a time.
      function zoneKind(zone, t) {
        var kind;
        if (zone.kind === 'named') return tableKind(zone.zone, t);
        if (zone.kind !== 'local') return [zone.offset, 0];
        kind = zone.zone === undefined ? undefined : tableKind(zone.zone, t);
        return [-DATE_ZONE_OFFSET(new DATE(t)), kind === undefined ? 0 : kind[1]];
      }

      // ---- The fields of a time in a zone, from the days since 1970-01-01 (the proleptic Gregorian calendar, by the days of an era of 400 years)
      // Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level Date Algorithms" (2021-09-01), civil_from_days,
      // https://howardhinnant.github.io/date_algorithms.html, donated to the public domain by its author.
      // Unlike the source, it computes in JavaScript numbers (doubles) and floors each division.
      function dateFields(t, offset) {
        var ms = t + offset * 60000, days = MATH_FLOOR(ms / 86400000), rest = ms - days * 86400000;
        var z = days + 719468, era = MATH_FLOOR(z / 146097), doe = z - era * 146097;
        var yoe = MATH_FLOOR((doe - MATH_FLOOR(doe / 1460) + MATH_FLOOR(doe / 36524) - MATH_FLOOR(doe / 146096)) / 365);
        var doy = doe - (365 * yoe + MATH_FLOOR(yoe / 4) - MATH_FLOOR(yoe / 100)), mp = MATH_FLOOR((5 * doy + 2) / 153);
        var month = mp < 10 ? mp + 3 : mp - 9;
        return {
          year: yoe + era * 400 + (month <= 2 ? 1 : 0),
          month: month,
          day: doy - MATH_FLOOR((153 * mp + 2) / 5) + 1,
          weekday: (((days + 4) % 7) + 7) % 7,
          hour: MATH_FLOOR(rest / 3600000),
          minute: MATH_FLOOR(rest / 60000) % 60,
          second: MATH_FLOOR(rest / 1000) % 60,
          millisecond: rest % 1000,
          offset: offset
        };
      }

      // ---- Patterns (UTS #35 field symbols; a pattern is a string)
      // A symbol's slot: the field it stands for (the hours of 12 and of 24 share one).
      function slotOf(c) {
        switch (c) {
          case 'G': return 'G';
          case 'y': case 'Y': case 'u': case 'U': case 'r': return 'y';
          case 'M': case 'L': return 'M';
          case 'E': case 'e': case 'c': return 'E';
          case 'd': return 'd';
          case 'h': case 'H': case 'K': case 'k': return 'h';
          case 'm': return 'm';
          case 's': return 's';
          case 'S': return 'S';
          case 'z': case 'v': case 'V': case 'O': case 'Z': case 'X': case 'x': return 'z';
          case 'a': return 'a';
        }
        return '';
      }
      var SLOTS = ['G', 'y', 'M', 'E', 'd', 'h', 'm', 's', 'S', 'z'];
      function isLetter(c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
      function repeat(c, n) { return new Array(n + 1).join(c); }
      // The pattern with each of its fields replaced by fn(symbol, length); the literal text is kept as it is.
      function mapFields(pattern, fn) {
        var out = '', i = 0, c, j;
        while (i < pattern.length) {
          c = pattern.charAt(i);
          if (c === "'") {
            j = pattern.indexOf("'", i + 1);
            if (j < 0) j = pattern.length - 1;
            out += pattern.slice(i, j + 1);
            i = j + 1;
          } else if (isLetter(c)) {
            j = i;
            while (j < pattern.length && pattern.charAt(j) === c) j++;
            out += fn(c, j - i);
            i = j;
          } else {
            out += c;
            i++;
          }
        }
        return out;
      }
      // The pattern as a list of literal text ({ c: '', v }) and fields ({ c, n }).
      function parseTokens(pattern) {
        var tokens = [], i = 0, c, j, text = '';
        function flush() { if (text !== '') { tokens.push({ c: '', n: 0, v: text }); text = ''; } }
        while (i < pattern.length) {
          c = pattern.charAt(i);
          if (c === "'") {
            if (pattern.charAt(i + 1) === "'") { text += "'"; i += 2; continue; }
            j = i + 1;
            while (j < pattern.length) {
              if (pattern.charAt(j) === "'") {
                if (pattern.charAt(j + 1) === "'") { text += "'"; j += 2; continue; }
                break;
              }
              text += pattern.charAt(j);
              j++;
            }
            i = j + 1;
          } else if (isLetter(c)) {
            flush();
            j = i;
            while (j < pattern.length && pattern.charAt(j) === c) j++;
            tokens.push({ c: c, n: j - i, v: '' });
            i = j;
          } else {
            text += c;
            i++;
          }
        }
        flush();
        return tokens;
      }
      function hourClass(c) { return c === 'h' || c === 'K' ? 12 : 24; }
      var HOUR_SYMBOL = { h11: 'K', h12: 'h', h23: 'H', h24: 'k' };

      // The fields of a pattern (slot -> { c, n }), the way a skeleton holds them: the symbols of a slot are one, the day period is not a field.
      function patternFields(pattern) {
        var fields = {};
        mapFields(pattern, function (c, n) {
          var slot = slotOf(c);
          if (slot !== '' && slot !== 'a') fields[slot] = { c: slot === 'h' ? (hourClass(c) === 12 ? 'h' : 'H') : slot === 'z' ? c : slot, n: n };
          return '';
        });
        return fields;
      }
      function skeletonKey(fields) {
        return SLOTS.map(function (slot) { return fields[slot] === undefined ? '' : repeat(fields[slot].c, fields[slot].n); }).join('');
      }
      // The skeletons of a language's data as { slots, fields: slot -> { c, n }, pattern }: the ones its data lists, then the ones its date and time styles make (made once).
      function skeletonList(data) {
        var list = data._list, skeletons, key, fields, slots, i, j, c, slot, seen = {};
        if (list !== undefined) return list;
        list = [];
        skeletons = data.dates.skeletons;
        for (key in skeletons) {
          fields = {};
          slots = [];
          for (i = 0; i < key.length; i = j) {
            c = key.charAt(i);
            for (j = i; j < key.length && key.charAt(j) === c; j++);
            slot = slotOf(c);
            fields[slot] = { c: c, n: j - i };
            slots.push(slot);
          }
          seen[skeletonKey(fields)] = true;
          list.push({ slots: slots, fields: fields, pattern: skeletons[key] });
        }
        [data.dates.dateStyles, data.dates.timeStyles].forEach(function (styles) {
          ['full', 'long', 'medium', 'short'].forEach(function (style) {
            fields = patternFields(styles[style]);
            key = skeletonKey(fields);
            if (seen[key] === true) return;
            seen[key] = true;
            list.push({ slots: SLOTS.filter(function (s) { return fields[s] !== undefined; }), fields: fields, pattern: styles[style] });
          });
        });
        hidden(data, '_list', list);
        return list;
      }
      function numericField(c, n) {
        return c === 'y' || c === 'd' || c === 'h' || c === 'H' || c === 'K' || c === 'k' || c === 'm' || c === 's' || c === 'S' || ((c === 'M' || c === 'L' || c === 'c') && n <= 2);
      }
      // Where a field's width stands among the kinds of text and digits (digits by their count, narrow text before short before long text), as a number to measure the distance of two widths by.
      function widthOf(slot, n) {
        if (slot === 'M' || slot === 'E' || slot === 'G') {
          if (slot === 'M' && n <= 2) return 256 + n;
          return n >= 5 ? -257 : n === 4 ? -259 : -258;
        }
        return 256 + n;
      }
      function fieldDistance(slot, requested, candidate) {
        if (slot === 'z') return (requested.c === candidate.c || (requested.c !== 'z' && candidate.c !== 'z') ? 0 : 2) + (requested.n === candidate.n ? 0 : 1);
        return MATH_ABS(widthOf(slot, requested.n) - widthOf(slot, candidate.n));
      }
      // The skeleton of the list that holds only fields of `slots` and covers the most of them, the nearest in widths (null when none).
      function bestRaw(list, request, slots) {
        var best = null, bestMissing = 0, bestDistance = 0, i, j, candidate, slot, ok, distance, missing;
        for (i = 0; i < list.length; i++) {
          candidate = list[i];
          ok = true;
          distance = 0;
          for (j = 0; j < candidate.slots.length; j++) {
            slot = candidate.slots[j];
            if (slots.indexOf(slot) < 0 || (slot === 'h' && hourClass(candidate.fields.h.c) !== hourClass(request.h.c))) { ok = false; break; }
            distance += fieldDistance(slot, request[slot], candidate.fields[slot]);
          }
          if (!ok) continue;
          missing = slots.length - candidate.slots.length;
          if (best === null || missing < bestMissing || (missing === bestMissing && distance < bestDistance)) {
            best = candidate;
            bestMissing = missing;
            bestDistance = distance;
          }
        }
        return best;
      }
      // The candidate's pattern with the widths the request asks for.  A field keeps its width when the request's equals the skeleton's, or when only one of the pattern and the skeleton says it in digits; the hour is 2 digits when asked for so, and the minute and the second keep the pattern's.
      function adjustPattern(candidate, request) {
        return mapFields(candidate.pattern, function (c, n) {
          var slot = slotOf(c), r = request[slot], k = candidate.fields[slot];
          if (r === undefined || k === undefined) return repeat(c, n);
          if (slot === 'z') return repeat(r.c, r.n);
          if (slot === 'h') return repeat(c, r.n === 2 ? 2 : n);
          if (slot === 'm' || slot === 's') return repeat(c, n);
          if (k.n === r.n || numericField(c, n) !== numericField(k.c, k.n)) return repeat(c, n);
          return repeat(c, r.n);
        });
      }
      // The pattern for some fields of one part of a date (the date, or the time): the best skeleton, then the skeletons of the fields it lacks appended to it.
      function partPattern(data, request, slots) {
        var list = skeletonList(data), names = data.dates.fieldNames, candidate = bestRaw(list, request, slots), result, missing, next, top, fragment, format, j;
        if (candidate === null) return '';
        result = adjustPattern(candidate, request);
        missing = slots.filter(function (s) { return candidate.slots.indexOf(s) < 0; });
        while (missing.length > 0) {
          next = bestRaw(list, request, missing);
          if (next === null) break;
          fragment = adjustPattern(next, request);
          top = next.slots[0];
          for (j = 1; j < next.slots.length; j++) if (SLOTS.indexOf(next.slots[j]) > SLOTS.indexOf(top)) top = next.slots[j];
          format = top === 'G' || top === 'y' || top === 'E' || top === 'z' ? '{0} {1}' : "{0} ('{2}': {1})";
          result = format.replace(/\{([012])\}/g, function (m, d) { return d === '0' ? result : d === '1' ? fragment : names[top]; });
          missing = missing.filter(function (s) { return next.slots.indexOf(s) < 0; });
        }
        return result;
      }
      // The pattern for the requested fields (request: slot -> { c, n }): one skeleton when one holds all of them, else the date and the time apart, joined as the width of the month says.
      function buildPattern(data, request) {
        var slots = SLOTS.filter(function (s) { return request[s] !== undefined; }), whole, date, time, datePart, timePart, style, fraction, pattern, done = false;
        if (slots.length === 1 && request.S !== undefined) return repeat('S', request.S.n);
        whole = bestRaw(skeletonList(data), request, slots);
        if (whole !== null && whole.slots.length === slots.length) {
          pattern = adjustPattern(whole, request);
        } else {
          datePart = slots.filter(function (s) { return s === 'G' || s === 'y' || s === 'M' || s === 'E' || s === 'd'; });
          timePart = slots.filter(function (s) { return s === 'h' || s === 'm' || s === 's' || s === 'z'; });
          date = datePart.length > 0 ? partPattern(data, request, datePart) : '';
          time = timePart.length > 0 ? partPattern(data, request, timePart) : '';
          if (date !== '' && time !== '') {
            style = request.M !== undefined && request.M.n === 4 ? (request.E !== undefined ? 'full' : 'long') : request.M !== undefined && request.M.n === 3 ? 'medium' : 'short';
            pattern = data.dates.dateTime[style].replace(/\{([01])\}/g, function (m, d) { return d === '0' ? time : date; });
          } else {
            pattern = date + time;
          }
        }
        // The fraction of a second goes after the seconds.
        if (request.S !== undefined) {
          fraction = repeat('S', request.S.n);
          pattern = mapFields(pattern, function (c, n) {
            if (c === 's' && !done) { done = true; return repeat(c, n) + '.' + fraction; }
            return repeat(c, n);
          });
          if (!done) pattern += ' ' + fraction;
        }
        return pattern;
      }
      // The pattern of a time style in the hour cycle asked for: the data's when it has that kind of hour, else made again from its fields.
      function styleTimePattern(data, style, hc) {
        var pattern = data.dates.timeStyles[style], cycle12 = hc === 'h11' || hc === 'h12', has12 = null, request = {};
        mapFields(pattern, function (c) { if (slotOf(c) === 'h') has12 = hourClass(c) === 12; return ''; });
        if (has12 === null || has12 === cycle12) return pattern;
        mapFields(pattern, function (c, n) {
          var slot = slotOf(c);
          if (slot !== '' && slot !== 'a') request[slot] = { c: slot === 'h' ? (cycle12 ? 'h' : 'H') : c, n: n };
          return '';
        });
        return buildPattern(data, request);
      }

      // ---- The fields of a time as text
      function pad(n, length) {
        var s = String(n);
        while (s.length < length) s = '0' + s;
        return s;
      }
      function gmtOffset(data, offset, long) {
        var sign = offset < 0 ? data.zones.minus || '-' : '+', a = MATH_ABS(offset), hours = MATH_FLOOR(a / 60), minutes = a % 60, text;
        text = long ? sign + pad2(hours) + ':' + pad2(minutes) : sign + hours + (minutes !== 0 ? ':' + pad2(minutes) : '');
        return data.zones.gmt.replace('{0}', text);
      }
      // The metazone of a zone of the table: the zones that share their names in the languages' data.
      var METAZONE = {
        __proto__: null,
        'Africa/Cairo': 'eastern-european', 'Africa/Johannesburg': 'south-africa', 'America/Anchorage': 'alaska', 'America/Chicago': 'central',
        'America/Denver': 'mountain', 'America/Los_Angeles': 'pacific', 'America/Mexico_City': 'central', 'America/New_York': 'eastern',
        'America/Sao_Paulo': 'brasilia', 'America/Toronto': 'eastern', 'Asia/Bangkok': 'indochina', 'Asia/Dubai': 'gulf',
        'Asia/Hong_Kong': 'hong-kong', 'Asia/Kolkata': 'india', 'Asia/Seoul': 'korea', 'Asia/Shanghai': 'china', 'Asia/Singapore': 'singapore',
        'Asia/Taipei': 'taipei', 'Asia/Tokyo': 'japan', 'Australia/Perth': 'australian-western', 'Australia/Sydney': 'australian-eastern',
        'Europe/Berlin': 'central-european', 'Europe/London': 'london', 'Europe/Madrid': 'central-european', 'Europe/Moscow': 'moscow',
        'Europe/Paris': 'central-european', 'Europe/Rome': 'central-european', 'Pacific/Auckland': 'new-zealand', 'Pacific/Honolulu': 'hawaii'
      };
      function zoneText(data, zone, f, c, n) {
        var z = data.zones, long = n >= 4, offset = f.offset, metazone, names, named;
        if (c === 'O') return gmtOffset(data, offset, long);
        if (zone.kind === 'utc') return c === 'z' ? (long ? z.utcLong : z.utcShort) : gmtOffset(data, 0, long);
        if (zone.kind === 'fixed' && offset === 0) return long ? z.zeroLong : z.zeroShort;
        metazone = zone.zone === undefined ? undefined : METAZONE[zone.zone];
        names = metazone === undefined ? undefined : (long ? z.long : z.short)[metazone];
        named = names === undefined ? undefined : names[f.dst];
        if (named !== undefined) return named;
        if (zone.zone !== undefined && offset === 0 && !long) return z.zeroShort;
        return gmtOffset(data, offset, long);
      }
      function fieldText(data, f, zone, c, n) {
        var d = data.dates, hour = f.hour, year;
        switch (c) {
          case 'G': return (n === 4 ? d.eras.long : n === 5 ? d.eras.narrow : d.eras.short)[f.year > 0 ? 1 : 0];
          case 'y':
            year = f.year > 0 ? f.year : 1 - f.year;
            return n === 2 ? pad(year % 100, 2) : pad(year, n);
          case 'M': case 'L': return n <= 2 ? pad(f.month, n) : (n === 3 ? (c === 'L' && d.months.alone) || d.months.short : n === 4 ? d.months.long : d.months.narrow)[f.month - 1];
          case 'E': case 'e': case 'c': return (n === 4 ? d.weekdays.long : n === 5 ? d.weekdays.narrow : d.weekdays.short)[f.weekday];
          case 'd': return pad(f.day, n);
          case 'a': return hour < 12 ? d.dayPeriods.am : d.dayPeriods.pm;
          case 'h': return pad(hour % 12 === 0 ? 12 : hour % 12, n);
          case 'K': return pad(hour % 12, n);
          case 'H': return pad(hour, n);
          case 'k': return pad(hour === 0 ? 24 : hour, n);
          case 'm': return pad(f.minute, n);
          case 's': return pad(f.second, n);
          case 'S': return (pad(f.millisecond, 3) + '000000').slice(0, n);
          case 'z': case 'O': case 'v': return zoneText(data, zone, f, c, n);
        }
        return '';
      }
      var PART_TYPE = {
        G: 'era', y: 'year', M: 'month', L: 'month', E: 'weekday', e: 'weekday', c: 'weekday', d: 'day', a: 'dayPeriod',
        h: 'hour', H: 'hour', K: 'hour', k: 'hour', m: 'minute', s: 'second', S: 'fractionalSecond', z: 'timeZoneName', O: 'timeZoneName', v: 'timeZoneName'
      };

      // ---- DateTimeFormat
      var WHO = 'Intl.DateTimeFormat';
      function digitsTag(value, name) {
        if (value !== undefined && !/^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i.test(value)) throw new RangeError('Invalid ' + name + ' : ' + value);
      }
      // The pattern of a format as tokens, and the fields it shows as resolvedOptions says them.
      function makeFormat(data, dateStyle, timeStyle, hc, request) {
        var pattern, extra, tokens, fields = {}, i, t;
        if (dateStyle !== undefined || timeStyle !== undefined) {
          pattern = dateStyle !== undefined ? data.dates.dateStyles[dateStyle] : '';
          if (timeStyle !== undefined) {
            extra = styleTimePattern(data, timeStyle, hc);
            pattern = dateStyle !== undefined ? data.dates.dateTime[dateStyle].replace(/\{([01])\}/g, function (m, d) { return d === '0' ? extra : pattern; }) : extra;
          }
        } else {
          pattern = buildPattern(data, request);
        }
        pattern = mapFields(pattern, function (c, n) { return repeat(slotOf(c) === 'h' ? HOUR_SYMBOL[hc] : c, n); });
        tokens = parseTokens(pattern);
        for (i = 0; i < tokens.length; i++) {
          t = tokens[i];
          switch (t.c) {
            case 'G': fields.era = t.n === 4 ? 'long' : t.n === 5 ? 'narrow' : 'short'; break;
            case 'y': fields.year = t.n === 2 ? '2-digit' : 'numeric'; break;
            case 'M': case 'L': fields.month = t.n === 1 ? 'numeric' : t.n === 2 ? '2-digit' : t.n === 3 ? 'short' : t.n === 4 ? 'long' : 'narrow'; break;
            case 'E': case 'e': case 'c': fields.weekday = t.n === 4 ? 'long' : t.n >= 5 ? 'narrow' : 'short'; break;
            case 'd': fields.day = t.n === 2 ? '2-digit' : 'numeric'; break;
            case 'h': case 'H': case 'K': case 'k':
              fields.hour = t.n === 2 ? '2-digit' : 'numeric';
              fields.hourCycle = t.c === 'h' ? 'h12' : t.c === 'K' ? 'h11' : t.c === 'H' ? 'h23' : 'h24';
              break;
            case 'm': fields.minute = t.n === 2 ? '2-digit' : 'numeric'; break;
            case 's': fields.second = t.n === 2 ? '2-digit' : 'numeric'; break;
            case 'S': fields.fractionalSecondDigits = t.n; break;
            case 'z': fields.timeZoneName = t.n >= 4 ? 'long' : 'short'; break;
            case 'O': fields.timeZoneName = t.n >= 4 ? 'longOffset' : 'shortOffset'; break;
            case 'v': fields.timeZoneName = t.n >= 4 ? 'longGeneric' : 'shortGeneric'; break;
          }
        }
        return { tokens: tokens, fields: fields };
      }
      // The most formats a language keeps; past it the kept ones are dropped and made again when asked for.
      var FORMATS_MAX = 256;
      // The format of makeFormat, made once for each language and each key of the styles, the hour cycle and the fields (the formats share it, and nothing changes it).
      function formatOf(data, dateStyle, timeStyle, hc, request) {
        var kept = data._formats, key, made;
        if (request === undefined) key = 'style ' + dateStyle + ' ' + timeStyle + ' ' + hc;
        else key = hc + ' ' + SLOTS.map(function (s) { return request[s] === undefined ? '' : request[s].c + request[s].n; }).join(' ');
        if (kept === undefined || kept.count >= FORMATS_MAX) {
          kept = { count: 0, formats: OBJECT_CREATE(null) };
          hidden(data, '_formats', kept);
        }
        made = kept.formats[key];
        if (made === undefined) {
          made = makeFormat(data, dateStyle, timeStyle, hc, request);
          kept.formats[key] = made;
          kept.count++;
        }
        return made;
      }
      // What a format is: the options read as the specification reads them, the pattern for them and the options as resolved.
      function createState(locales, options, required, defaults) {
        var requested = canonicalizeLocaleList(locales), calendar, numberingSystem, hour12, hourCycle, zone, resolved, data;
        var weekday, era, year, month, day, dayPeriod, hour, minute, second, fraction, zoneName, dateStyle, timeStyle, needDefaults, hc, request, made, keys;
        options = options === undefined ? OBJECT_CREATE(null) : toObject(options);
        getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', WHO);
        calendar = getOption(options, 'calendar', 'string', undefined, undefined, WHO);
        digitsTag(calendar, 'calendar');
        numberingSystem = getOption(options, 'numberingSystem', 'string', undefined, undefined, WHO);
        digitsTag(numberingSystem, 'numberingSystem');
        hour12 = getOption(options, 'hour12', 'boolean', undefined, undefined, WHO);
        hourCycle = getOption(options, 'hourCycle', 'string', ['h11', 'h12', 'h23', 'h24'], undefined, WHO);
        if (hour12 !== undefined) hourCycle = undefined;
        resolved = resolveLocale(requested, ['ca', 'hc', 'nu']);
        data = resolved.data;
        zone = makeZone(options.timeZone);
        weekday = getOption(options, 'weekday', 'string', ['narrow', 'short', 'long'], undefined, WHO);
        era = getOption(options, 'era', 'string', ['narrow', 'short', 'long'], undefined, WHO);
        year = getOption(options, 'year', 'string', ['2-digit', 'numeric'], undefined, WHO);
        month = getOption(options, 'month', 'string', ['2-digit', 'numeric', 'narrow', 'short', 'long'], undefined, WHO);
        day = getOption(options, 'day', 'string', ['2-digit', 'numeric'], undefined, WHO);
        dayPeriod = getOption(options, 'dayPeriod', 'string', ['narrow', 'short', 'long'], undefined, WHO);
        hour = getOption(options, 'hour', 'string', ['2-digit', 'numeric'], undefined, WHO);
        minute = getOption(options, 'minute', 'string', ['2-digit', 'numeric'], undefined, WHO);
        second = getOption(options, 'second', 'string', ['2-digit', 'numeric'], undefined, WHO);
        fraction = getNumberOption(options, 'fractionalSecondDigits', 1, 3, undefined);
        zoneName = getOption(options, 'timeZoneName', 'string', ['short', 'long', 'shortOffset', 'longOffset', 'shortGeneric', 'longGeneric'], undefined, WHO);
        getOption(options, 'formatMatcher', 'string', ['basic', 'best fit'], 'best fit', WHO);
        dateStyle = getOption(options, 'dateStyle', 'string', ['full', 'long', 'medium', 'short'], undefined, WHO);
        timeStyle = getOption(options, 'timeStyle', 'string', ['full', 'long', 'medium', 'short'], undefined, WHO);

        // The fields asked for, with the defaults of the method; a style takes no field.
        if (dateStyle !== undefined || timeStyle !== undefined) {
          if (weekday !== undefined || era !== undefined || year !== undefined || month !== undefined || day !== undefined || dayPeriod !== undefined ||
              hour !== undefined || minute !== undefined || second !== undefined || fraction !== undefined || zoneName !== undefined) throw new TypeError('dateStyle and timeStyle choose the fields, so no date or time field can be given beside them');
          if (required === 'date' && timeStyle !== undefined) throw new TypeError('only a date is written here, so timeStyle cannot be given');
          if (required === 'time' && dateStyle !== undefined) throw new TypeError('only a time is written here, so dateStyle cannot be given');
        } else {
          needDefaults = true;
          if ((required === 'date' || required === 'any') && (weekday !== undefined || year !== undefined || month !== undefined || day !== undefined)) needDefaults = false;
          if ((required === 'time' || required === 'any') && (dayPeriod !== undefined || hour !== undefined || minute !== undefined || second !== undefined || fraction !== undefined)) needDefaults = false;
          if (needDefaults && (defaults === 'date' || defaults === 'all')) { year = 'numeric'; month = 'numeric'; day = 'numeric'; }
          if (needDefaults && (defaults === 'time' || defaults === 'all')) { hour = 'numeric'; minute = 'numeric'; second = 'numeric'; }
        }

        // The hour cycle: the option, else the extension's, else the locale's.
        hc = hour12 !== undefined ? (hour12 ? data.hourCycle12 : data.hourCycle24) : hourCycle !== undefined ? hourCycle : resolved.keys.hc !== undefined ? resolved.keys.hc : data.hourCycle;

        // The pattern and the fields it shows: the same for every format of the language with the same styles, hour cycle and fields.
        if (dateStyle === undefined && timeStyle === undefined) {
          request = {};
          if (weekday !== undefined) request.E = { c: 'E', n: weekday === 'long' ? 4 : weekday === 'narrow' ? 5 : 3 };
          if (era !== undefined) request.G = { c: 'G', n: era === 'long' ? 4 : era === 'narrow' ? 5 : 1 };
          if (year !== undefined) request.y = { c: 'y', n: year === '2-digit' ? 2 : 1 };
          if (month !== undefined) request.M = { c: 'M', n: month === '2-digit' ? 2 : month === 'numeric' ? 1 : month === 'short' ? 3 : month === 'long' ? 4 : 5 };
          if (day !== undefined) request.d = { c: 'd', n: day === '2-digit' ? 2 : 1 };
          if (hour !== undefined) request.h = { c: hc === 'h11' || hc === 'h12' ? 'h' : 'H', n: hour === '2-digit' ? 2 : 1 };
          if (minute !== undefined) request.m = { c: 'm', n: minute === '2-digit' ? 2 : 1 };
          if (second !== undefined) request.s = { c: 's', n: second === '2-digit' ? 2 : 1 };
          if (fraction !== undefined) request.S = { c: 'S', n: fraction };
          if (zoneName !== undefined) request.z = { c: zoneName === 'short' || zoneName === 'long' ? 'z' : zoneName.indexOf('Offset') >= 0 ? 'O' : 'v', n: zoneName.indexOf('short') === 0 ? 1 : 4 };
        }
        made = formatOf(data, dateStyle, timeStyle, hc, request);

        // The locale as resolved: the keywords of the extension that no option overrides.
        keys = [];
        if (resolved.keys.ca !== undefined && (calendar === undefined || calendar === resolved.keys.ca)) keys.push('ca-' + resolved.keys.ca);
        if (resolved.keys.hc !== undefined && resolved.keys.hc === hc) keys.push('hc-' + resolved.keys.hc);
        if (resolved.keys.nu !== undefined && (numberingSystem === undefined || numberingSystem === resolved.keys.nu)) keys.push('nu-' + resolved.keys.nu);
        return {
          data: data,
          locale: resolved.base + (keys.length > 0 ? '-u-' + keys.join('-') : ''),
          zone: zone,
          tokens: made.tokens,
          fields: made.fields,
          dateStyle: dateStyle,
          timeStyle: timeStyle,
          bound: null
        };
      }
      // The time value of a date argument (the current time for undefined), cut as TimeClip does.
      function clipTime(date) {
        var t = date === undefined ? DATE_NOW() : Number(date);
        if (t !== t || MATH_ABS(t) > 8.64e15) throw new RangeError('Invalid time value');
        return t < 0 ? -MATH_FLOOR(-t) : MATH_FLOOR(t);
      }
      function formatParts(state, t) {
        var kind = zoneKind(state.zone, t), f = dateFields(t, kind[0]), parts = [], i, token, text, type, last;
        f.dst = kind[1];
        for (i = 0; i < state.tokens.length; i++) {
          token = state.tokens[i];
          if (token.c === '') {
            text = token.v;
            type = 'literal';
          } else {
            text = fieldText(state.data, f, state.zone, token.c, token.n);
            type = PART_TYPE[token.c] || 'literal';
          }
          last = parts.length > 0 ? parts[parts.length - 1] : null;
          if (type === 'literal' && last !== null && last.type === 'literal') last.value += text;
          else parts.push({ type: type, value: text });
        }
        return parts;
      }
      function formatTime(state, t) {
        var parts = formatParts(state, t), out = '', i;
        for (i = 0; i < parts.length; i++) out += parts[i].value;
        return out;
      }
      function dtfState(object, method) {
        var state = WEAK_MAP_GET(DTF_STATE, object);
        if (state === undefined) throw new TypeError('Method ' + WHO + '.prototype.' + method + ' called on incompatible receiver ' + String(object));
        return state;
      }
      function DateTimeFormat() {
        var self = new.target ? this : OBJECT_CREATE(DateTimeFormat.prototype);
        WEAK_MAP_SET(DTF_STATE, self, createState(arguments[0], arguments[1], 'any', 'date'));
        BRAND_PLATFORM(self, 'Intl.DateTimeFormat');
        return self;
      }
      tag(DateTimeFormat, 'Intl.DateTimeFormat');
      hidden(DateTimeFormat, 'supportedLocalesOf', supportedLocalesOf);
      (function () {
        // format is a getter of a function bound to the format.
        var formatGetter = function () {
          var state = dtfState(this, 'format');
          if (state.bound === null) state.bound = function (date) { return formatTime(state, clipTime(date)); };
          return state.bound;
        };
        OBJECT_DEFINE_PROPERTY(formatGetter, 'name', { __proto__: null, value: 'get format' });
        OBJECT_DEFINE_PROPERTY(DateTimeFormat.prototype, 'format', { __proto__: null, get: formatGetter, configurable: true, enumerable: false });
      })();
      hidden(DateTimeFormat.prototype, 'formatToParts', function formatToParts(date) {
        return formatParts(dtfState(this, 'formatToParts'), clipTime(date));
      });
      hidden(DateTimeFormat.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = dtfState(this, 'resolvedOptions'), f = state.fields, o = {}, keys = ['weekday', 'era', 'year', 'month', 'day', 'hour', 'minute', 'second', 'fractionalSecondDigits', 'timeZoneName'], i;
        o.locale = state.locale;
        o.calendar = 'gregory';
        o.numberingSystem = 'latn';
        o.timeZone = state.zone.id;
        if (f.hourCycle !== undefined) {
          o.hourCycle = f.hourCycle;
          o.hour12 = f.hourCycle === 'h11' || f.hourCycle === 'h12';
        }
        if (state.dateStyle !== undefined || state.timeStyle !== undefined) {
          if (state.dateStyle !== undefined) o.dateStyle = state.dateStyle;
          if (state.timeStyle !== undefined) o.timeStyle = state.timeStyle;
        } else {
          for (i = 0; i < keys.length; i++) if (f[keys[i]] !== undefined) o[keys[i]] = f[keys[i]];
        }
        return o;
      });

      // Date.prototype.toLocale*String over the same formats.
      var DEFAULT_DATE_STATES = {};
      function dateToLocale(date, locales, options, required, defaults) {
        var t = DATE_VALUE(date), state;
        if (t !== t) return 'Invalid Date';
        if (locales === undefined && options === undefined) {
          // The format of the default locale and time zone is made once for each method.
          if (DEFAULT_DATE_STATES[required] === undefined) DEFAULT_DATE_STATES[required] = createState(undefined, undefined, required, defaults);
          state = DEFAULT_DATE_STATES[required];
        } else {
          state = createState(locales, options, required, defaults);
        }
        return formatTime(state, t);
      }
      function toLocaleString() { return dateToLocale(this, arguments[0], arguments[1], 'any', 'all'); }
      function toLocaleDateString() { return dateToLocale(this, arguments[0], arguments[1], 'date', 'date'); }
      function toLocaleTimeString() { return dateToLocale(this, arguments[0], arguments[1], 'time', 'time'); }
      hidden(Date.prototype, 'toLocaleString', toLocaleString);
      hidden(Date.prototype, 'toLocaleDateString', toLocaleDateString);
      hidden(Date.prototype, 'toLocaleTimeString', toLocaleTimeString);

      // ---- Decimal numbers: { k: 0 for a number, 1 for infinity, 2 for NaN; neg; d: the digits without a zero at either end ('' for zero); e: the power of ten of the last digit }
      var BIG = BigInt;
      var STRING_TRIM = UNCURRY(String.prototype.trim);
      var RE_DECIMAL = /^([0-9]*)\.?([0-9]*)(?:[eE]([+-]?[0-9]+))?$/;
      var RE_NUMERIC_LITERAL = /^([+-]?)((?:[0-9]+\.?[0-9]*|\.[0-9]+)(?:[eE][+-]?[0-9]+)?)$/;
      function zeros(n) { return n > 0 ? repeat('0', n) : ''; }
      function makeDecimal(neg, digits, exp) {
        var i = 0, n = digits.length;
        while (i < n && digits.charAt(i) === '0') i++;
        digits = digits.slice(i);
        n = digits.length;
        while (n > 0 && digits.charAt(n - 1) === '0') { n--; exp++; }
        return { k: 0, neg: neg, d: digits.slice(0, n), e: n === 0 ? 0 : exp };
      }
      function parseDecimal(neg, text) {
        var m = RE_DECIMAL.exec(text);
        return makeDecimal(neg, m[1] + m[2], (m[3] === undefined ? 0 : Number(m[3])) - m[2].length);
      }
      // The value of a number, a string (read as a decimal literal, exactly), a BigInt or anything else (as Number reads it).
      function toDecimal(value) {
        var s, m, n;
        if (typeof value === 'object' && value !== null) value = Number(value);
        if (typeof value === 'bigint') return value < 0n ? parseDecimal(true, String(-value)) : parseDecimal(false, String(value));
        if (typeof value === 'string') {
          s = STRING_TRIM(value);
          if (s === '') return makeDecimal(false, '', 0);
          m = RE_NUMERIC_LITERAL.exec(s);
          if (m) return parseDecimal(m[1] === '-', m[2]);
        }
        n = typeof value === 'number' ? value : Number(value);
        if (n !== n) return { k: 2, neg: false, d: '', e: 0 };
        if (n === Infinity || n === -Infinity) return { k: 1, neg: n < 0, d: '', e: 0 };
        return parseDecimal(n < 0 || (n === 0 && 1 / n < 0), String(MATH_ABS(n)));
      }
      function magnitude(x) { return x.e + x.d.length - 1; }
      function scaleDecimal(x, k) { return { k: 0, neg: x.neg, d: x.d, e: x.d === '' ? 0 : x.e + k }; }
      // x rounded to a multiple of `increment` units of 10^pos (the way `mode` says; the sign is in x, the rounding is of its size).
      function roundDecimal(x, pos, mode, increment) {
        var shift = pos - x.e, n, q, rem, base, inc, r, lower, twice, whole, cmp, exact, up;
        if (x.d === '' || (shift <= 0 && increment === 1)) return x;
        n = BIG(x.d);
        if (shift <= 0) { q = n * 10n ** BIG(-shift); rem = 0n; base = 1n; }
        else { base = 10n ** BIG(shift); q = n / base; rem = n % base; }
        inc = BIG(increment);
        r = q % inc;
        lower = q - r;
        exact = r === 0n && rem === 0n;
        twice = 2n * (r * base + rem);
        whole = inc * base;
        cmp = twice < whole ? -1 : twice === whole ? 0 : 1;
        switch (mode) {
          case 'ceil': up = !exact && !x.neg; break;
          case 'floor': up = !exact && x.neg; break;
          case 'expand': up = !exact; break;
          case 'trunc': up = false; break;
          case 'halfCeil': up = cmp > 0 || (cmp === 0 && !x.neg); break;
          case 'halfFloor': up = cmp > 0 || (cmp === 0 && x.neg); break;
          case 'halfTrunc': up = cmp > 0; break;
          case 'halfEven': up = cmp > 0 || (cmp === 0 && (lower / inc) % 2n === 1n); break;
          default: up = cmp >= 0; break;
        }
        return makeDecimal(x.neg, String(up ? lower + inc : lower), pos);
      }

      // ---- The options of a number format
      var ROUNDING_MODES = ['ceil', 'floor', 'expand', 'trunc', 'halfCeil', 'halfFloor', 'halfExpand', 'halfTrunc', 'halfEven'];
      var ROUNDING_INCREMENTS = [1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500, 5000];
      var NOTATIONS = ['standard', 'scientific', 'engineering', 'compact'];
      // The currencies whose digits are not two (the standard's list; others have two).
      var CURRENCY_DIGITS = {
        0: ' AFN ALL BIF CLP COP DJF GNF HUF IDR IQD IRR ISK JPY KMF KPW KRW LAK LBP MGA MMK PKR PYG RSD RWF SLL SOS SYP UGX VND VUV XAF XOF XPF YER ',
        3: ' BHD JOD KWD LYD OMR TND '
      };
      function currencyDigits(code) {
        var key = ' ' + code + ' ';
        return CURRENCY_DIGITS[0].indexOf(key) >= 0 ? 0 : CURRENCY_DIGITS[3].indexOf(key) >= 0 ? 3 : 2;
      }
      function defaultNumberOption(value, minimum, maximum, fallback, name) {
        if (value === undefined) return fallback;
        value = Number(value);
        if (value !== value || value < minimum || value > maximum) throw new RangeError(name + ' value is out of range.');
        return MATH_FLOOR(value);
      }
      // The digit options (SetNumberFormatDigitOptions): the integer digits, the fraction or significant digits and the way a number is rounded to them.
      function setDigitOptions(state, options, mnfdDefault, mxfdDefault, notation, who) {
        var mnid = getNumberOption(options, 'minimumIntegerDigits', 1, 21, 1), mnfd = options.minimumFractionDigits, mxfd = options.maximumFractionDigits;
        var mnsd = options.minimumSignificantDigits, mxsd = options.maximumSignificantDigits, increment, mode, priority, trailing, hasSd, hasFd, needSd = true, needFd = true, type;
        increment = getNumberOption(options, 'roundingIncrement', 1, 5000, 1);
        if (ROUNDING_INCREMENTS.indexOf(increment) < 0) throw new RangeError('roundingIncrement value is out of range.');
        mode = getOption(options, 'roundingMode', 'string', ROUNDING_MODES, 'halfExpand', who);
        priority = getOption(options, 'roundingPriority', 'string', ['auto', 'morePrecision', 'lessPrecision'], 'auto', who);
        trailing = getOption(options, 'trailingZeroDisplay', 'string', ['auto', 'stripIfInteger'], 'auto', who);
        hasSd = mnsd !== undefined || mxsd !== undefined;
        hasFd = mnfd !== undefined || mxfd !== undefined;
        if (priority === 'auto') {
          needSd = hasSd;
          if (needSd || (!hasFd && notation === 'compact')) needFd = false;
        }
        if (needSd) {
          if (hasSd) {
            mnsd = defaultNumberOption(mnsd, 1, 21, 1, 'minimumSignificantDigits');
            mxsd = defaultNumberOption(mxsd, mnsd, 21, 21, 'maximumSignificantDigits');
          } else {
            mnsd = 1;
            mxsd = 21;
          }
        }
        if (needFd) {
          if (hasFd) {
            mnfd = defaultNumberOption(mnfd, 0, 100, undefined, 'minimumFractionDigits');
            mxfd = defaultNumberOption(mxfd, 0, 100, undefined, 'maximumFractionDigits');
            if (mnfd === undefined) mnfd = Math.min(mnfdDefault, mxfd);
            else if (mxfd === undefined) mxfd = Math.max(mxfdDefault, mnfd);
            else if (mnfd > mxfd) throw new RangeError('maximumFractionDigits value is out of range.');
          } else {
            mnfd = mnfdDefault;
            mxfd = mxfdDefault;
          }
        }
        if (!needSd && !needFd) {
          mnfd = 0;
          mxfd = 0;
          mnsd = 1;
          mxsd = 2;
          type = 'morePrecision';
          priority = 'morePrecision';
        } else if (priority === 'morePrecision' || priority === 'lessPrecision') {
          type = priority;
        } else {
          type = hasSd ? 'significant' : 'fraction';
        }
        if (increment !== 1) {
          if (type !== 'fraction') throw new TypeError('roundingIncrement works only when the rounding is by fraction digits');
          if (mxfd !== mnfd) throw new RangeError('maximumFractionDigits value is out of range.');
        }
        state.mnid = mnid;
        state.mnfd = mnfd;
        state.mxfd = mxfd;
        state.mnsd = mnsd;
        state.mxsd = mxsd;
        state.roundingIncrement = increment;
        state.roundingMode = mode;
        state.roundingPriority = trailing === 'stripIfInteger' ? 'auto' : priority;
        state.roundingType = type;
        state.trailingZeroDisplay = trailing;
      }
      // The options a number format and the plural rules share: the locale, the notation and the digits.  `plural` is for the plural rules, which have neither a style nor a sign nor a grouping.
      // The units of the standard's list; a compound is one of them per another.
      var UNITS = ('acre bit byte celsius centimeter day degree fahrenheit fluid-ounce foot gallon gigabit gigabyte gram hectare hour inch kilobit ' +
        'kilobyte kilogram kilometer liter megabit megabyte meter microsecond mile mile-scandinavian milliliter millimeter millisecond minute month ' +
        'nanosecond ounce percent petabyte pound second stone terabit terabyte week yard year').split(' ');
      function isUnit(unit) {
        var parts = unit.split('-per-');
        return parts.length <= 2 && UNITS.indexOf(parts[0]) >= 0 && (parts.length === 1 || UNITS.indexOf(parts[1]) >= 0);
      }
      // The pattern of a unit ({0} stands for the number) for a plural category: an entry of the data is [long, short, narrow], each a pattern or [one, other].
      function unitForm(entry, display, category) {
        var form = entry[display === 'long' ? 0 : display === 'short' ? 1 : 2];
        return typeof form === 'string' ? form : form[category === 'one' ? 0 : 1];
      }
      function unitPattern(state, category) {
        var units = state.data.units, unit = state.unit, parts, denominator, display, own;
        if (units.names[unit] !== undefined) return unitForm(units.names[unit], state.unitDisplay, category);
        // A compound with no name of its own is the numerator per the denominator: its own way to stand under one, or its name of one.
        parts = unit.split('-per-');
        display = state.unitDisplay === 'long' ? 0 : state.unitDisplay === 'short' ? 1 : 2;
        own = units.perUnit === undefined ? undefined : units.perUnit[parts[1]];
        if (own !== undefined) return own[display].replace('{0}', function () { return unitForm(units.names[parts[0]], state.unitDisplay, category); });
        denominator = unitForm(units.names[parts[1]], state.unitDisplay, 'one').replace('{0}', '').replace(/^\s+|\s+$/g, '');
        return units.per[display]
          .replace('{0}', function () { return unitForm(units.names[parts[0]], state.unitDisplay, category); })
          .replace('{1}', function () { return denominator; });
      }
      // The text before or after the number in a unit's pattern as parts: the spaces are literal, the rest is the unit.
      function pushUnit(parts, text) {
        var m = /^(\s*)([\s\S]*?)(\s*)$/.exec(text);
        pushText(parts, 'literal', m[1]);
        pushText(parts, 'unit', m[2]);
        pushText(parts, 'literal', m[3]);
      }
      function createNumberState(locales, options, who, plural) {
        var requested = canonicalizeLocaleList(locales), resolved, numberingSystem, style = 'decimal', currency, currencyDisplay, currencySign, unit, unitDisplay, notation, compactDisplay;
        var useGrouping, signDisplay, state = {}, digits, grouping, keys, type, pattern, data;
        if (options === null && plural) throw new TypeError(who + ' called on null or undefined');
        options = options === undefined ? OBJECT_CREATE(null) : toObject(options);
        getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', who);
        if (plural) {
          type = getOption(options, 'type', 'string', ['cardinal', 'ordinal'], 'cardinal', who);
        } else {
          numberingSystem = getOption(options, 'numberingSystem', 'string', undefined, undefined, who);
          digitsTag(numberingSystem, 'numberingSystem');
        }
        resolved = resolveLocale(requested, plural ? [] : ['nu']);
        data = resolved.data;
        if (!plural) {
          style = getOption(options, 'style', 'string', ['decimal', 'percent', 'currency', 'unit'], 'decimal', who);
          currency = getOption(options, 'currency', 'string', undefined, undefined, who);
          if (currency !== undefined && !/^[A-Za-z]{3}$/.test(currency)) throw new RangeError('\'' + currency + '\' is not a currency code of three letters');
          if (style === 'currency' && currency === undefined) throw new TypeError('The currency style needs the currency option.');
          currencyDisplay = getOption(options, 'currencyDisplay', 'string', ['code', 'symbol', 'narrowSymbol', 'name'], 'symbol', who);
          currencySign = getOption(options, 'currencySign', 'string', ['standard', 'accounting'], 'standard', who);
          unit = getOption(options, 'unit', 'string', undefined, undefined, who);
          if (unit !== undefined && !isUnit(unit)) throw new RangeError('\'' + unit + '\' is not a unit Intl.NumberFormat knows');
          if (style === 'unit' && unit === undefined) throw new TypeError('The unit style needs the unit option.');
          unitDisplay = getOption(options, 'unitDisplay', 'string', ['short', 'narrow', 'long'], 'short', who);
        }
        notation = getOption(options, 'notation', 'string', NOTATIONS, 'standard', who);
        if (style === 'currency' && notation === 'standard') {
          digits = currencyDigits(currency.toUpperCase());
          setDigitOptions(state, options, digits, digits, notation, who);
        } else {
          setDigitOptions(state, options, 0, style === 'percent' ? 0 : 3, notation, who);
        }
        compactDisplay = getOption(options, 'compactDisplay', 'string', ['short', 'long'], 'short', who);
        if (!plural) {
          grouping = options.useGrouping;
          if (grouping === undefined) useGrouping = notation === 'compact' ? 'min2' : 'auto';
          else if (grouping === true) useGrouping = 'always';
          else if (!grouping) useGrouping = false;
          else {
            useGrouping = String(grouping);
            if (useGrouping === 'true' || useGrouping === 'false') useGrouping = notation === 'compact' ? 'min2' : 'auto';
            else if (useGrouping !== 'min2' && useGrouping !== 'auto' && useGrouping !== 'always') throw new RangeError(useGrouping + ' is out of range for the useGrouping option of ' + who);
          }
          signDisplay = getOption(options, 'signDisplay', 'string', ['auto', 'never', 'always', 'exceptZero', 'negative'], 'auto', who);
        }
        keys = [];
        if (!plural && resolved.keys.nu !== undefined && (numberingSystem === undefined || numberingSystem === resolved.keys.nu)) keys.push('nu-' + resolved.keys.nu);
        state.data = data;
        state.locale = plural && !resolved.fallback ? splitTag(resolved.base).language : resolved.base + (keys.length > 0 ? '-u-' + keys.join('-') : '');
        state.type = type;
        state.style = style;
        state.currency = currency === undefined ? undefined : currency.toUpperCase();
        state.currencyDisplay = currencyDisplay;
        state.currencySign = signDisplay === 'never' ? 'standard' : currencySign;
        state.unit = unit;
        state.unitDisplay = unitDisplay;
        state.notation = notation;
        state.compactDisplay = compactDisplay;
        state.useGrouping = useGrouping;
        state.signDisplay = signDisplay;
        // A compact number is grouped from five digits when the grouping is left to the locale.
        state.groupMinimum = useGrouping === false ? 0 : useGrouping === 'always' ? 1 : useGrouping === 'min2' || notation === 'compact' ? Math.max(2, data.numbers.minimumGroupingDigits) : data.numbers.minimumGroupingDigits;
        if (!plural) {
          pattern = data.numbers.patterns[style === 'percent' ? 'percent' : style === 'currency' && currencyDisplay !== 'name' ? (currencySign === 'accounting' ? 'accounting' : 'currency') : 'decimal'];
          state.pattern = parsePattern(pattern);
        }
        state.bound = null;
        return state;
      }

      // ---- Patterns of a number: the text before and after the digits, as tokens (a literal, or the sign, the percent sign or the currency)
      function patternTokens(text) {
        var out = [], literal = '', i, c;
        for (i = 0; i < text.length; i++) {
          c = text.charAt(i);
          if (c === '\u00a4' || c === '%' || c === '-' || c === '+') {
            if (literal !== '') { out.push({ t: '', v: literal }); literal = ''; }
            out.push({ t: c === '\u00a4' ? 'currency' : c === '%' ? 'percent' : c === '-' ? 'minus' : 'plus', v: '' });
          } else {
            literal += c;
          }
        }
        if (literal !== '') out.push({ t: '', v: literal });
        return out;
      }
      function parseAffixes(text) {
        var m = /[#0,.]+/.exec(text), index = m ? m.index : text.length;
        return { prefix: patternTokens(text.slice(0, index)), suffix: patternTokens(m ? text.slice(index + m[0].length) : '') };
      }
      // A pattern: its affixes, and a negative number's when the pattern says them (after a ;).
      function parsePattern(text) {
        var i = text.indexOf(';');
        return { pos: parseAffixes(i < 0 ? text : text.slice(0, i)), neg: i < 0 ? null : parseAffixes(text.slice(i + 1)) };
      }

      // ---- Rounding a number to the digits of the format
      // The compact forms of the display asked for (a currency written as a symbol or a code has the short ones only).
      function compactList(state) {
        return state.compactDisplay === 'long' && !(state.style === 'currency' && state.currencyDisplay !== 'name') ? state.data.numbers.compactLong : state.data.numbers.compactShort;
      }
      function exponentFor(state, mag) {
        var list, i, exponent = 0;
        if (state.notation === 'scientific') return mag;
        if (state.notation === 'engineering') return mag - (((mag % 3) + 3) % 3);
        if (state.notation === 'compact') {
          list = compactList(state);
          for (i = 0; i < list.length; i++) if (list[i][0] <= mag) exponent = list[i][0];
        }
        return exponent;
      }
      // x rounded the way the format says: { r: the rounded number, low: the last position shown (0 or below) }.
      function roundToDigits(state, x) {
        var type = state.roundingType, f = null, s = null, mag, r, top, low;
        if (type === 'fraction' || type === 'morePrecision' || type === 'lessPrecision') {
          r = roundDecimal(x, -state.mxfd, state.roundingMode, state.roundingIncrement);
          low = Math.min(-state.mnfd, r.d === '' ? 0 : r.e);
          if (state.trailingZeroDisplay === 'stripIfInteger' && (r.d === '' || r.e >= 0)) low = 0;
          f = { r: r, low: low, magnitude: -state.mxfd };
        }
        if (type === 'significant' || type === 'morePrecision' || type === 'lessPrecision') {
          mag = x.d === '' ? 0 : magnitude(x);
          r = roundDecimal(x, mag - state.mxsd + 1, state.roundingMode, state.roundingIncrement);
          top = r.d === '' ? 0 : magnitude(r);
          low = Math.min(0, r.d === '' ? 0 : r.e, top - state.mnsd + 1);
          if (state.trailingZeroDisplay === 'stripIfInteger' && (r.d === '' || r.e >= 0)) low = 0;
          s = { r: r, low: low, magnitude: top - state.mxsd + 1 };
        }
        if (f === null) return s;
        if (s === null) return f;
        if (type === 'morePrecision') return s.magnitude <= f.magnitude ? s : f;
        return s.magnitude <= f.magnitude ? f : s;
      }
      // The power of ten of the notation's exponent for x (the compact and the scientific forms), which the rounding may carry up.
      function computeExponent(state, x) {
        var mag, exponent, rounded, newMagnitude;
        if (x.d === '' || state.notation === 'standard') return 0;
        mag = magnitude(x);
        exponent = exponentFor(state, mag);
        rounded = roundToDigits(state, scaleDecimal(x, -exponent)).r;
        if (rounded.d === '') return exponent;
        newMagnitude = magnitude(rounded);
        if (newMagnitude === mag - exponent) return exponent;
        return exponentFor(state, mag + 1);
      }
      // The integer digits and the fraction digits of a rounded number as text.
      function digitsText(res, mnid) {
        var r = res.r, d = r.d, e = r.e, length = d.length, whole, fraction = '';
        if (d === '') whole = '0';
        else if (e >= 0) whole = d + zeros(e);
        else if (-e >= length) whole = '0';
        else whole = d.slice(0, length + e);
        if (d !== '' && e < 0) fraction = -e >= length ? zeros(-e - length) + d : d.slice(length + e);
        while (fraction.length < -res.low) fraction += '0';
        while (whole.length < mnid) whole = '0' + whole;
        return { whole: whole, fraction: fraction };
      }
      // The operands of the plural rules for a number shown: its digits as they are shown, or with the power of ten they are divided by put back (shift), and the exponent of its compact form.
      function pluralOperands(res, text, shift, exponent) {
        var fraction, trimmed, length;
        if (shift !== 0) text = digitsText({ r: scaleDecimal(res.r, shift), low: Math.min(0, res.low + shift) }, 1);
        fraction = text.fraction;
        trimmed = fraction;
        while (trimmed.length > 0 && trimmed.charAt(trimmed.length - 1) === '0') trimmed = trimmed.slice(0, trimmed.length - 1);
        length = trimmed.length;
        return {
          n: Number(text.whole + (fraction === '' ? '' : '.' + fraction)), i: Number(text.whole), v: fraction.length, w: length,
          f: fraction === '' ? 0 : Number(fraction), t: length === 0 ? 0 : Number(trimmed), e: exponent
        };
      }
      // What a number comes to be shown as, without the signs and the affixes: the parts of its digits, the plural category and whether it is zero.
      function formatNumeric(state, x) {
        var nm = state.data.numbers, exponent = 0, res, text, groups, parts = [], i, category, valueCategory, list, entry, pattern, index, plurals = state.data.plurals;
        if (x.k === 2) return { parts: [{ type: 'nan', value: nm.nan }], category: 'other', valueCategory: 'other', zero: true, compact: null };
        if (x.k === 1) return { parts: [{ type: 'infinity', value: nm.infinity }], category: 'other', valueCategory: 'other', zero: false, compact: null };
        exponent = computeExponent(state, x);
        res = roundToDigits(state, scaleDecimal(x, -exponent));
        text = digitsText(res, state.mnid);
        category = plurals.cardinal(pluralOperands(res, text, 0, state.notation === 'compact' ? exponent : 0));
        valueCategory = exponent === 0 ? category : plurals.cardinal(pluralOperands(res, text, exponent, 0));
        if (state.groupMinimum > 0 && text.whole.length >= 3 + state.groupMinimum) {
          index = text.whole.length % 3 || 3;
          groups = [text.whole.slice(0, index)];
          for (; index < text.whole.length; index += 3) groups.push(text.whole.slice(index, index + 3));
        } else {
          groups = [text.whole];
        }
        for (i = 0; i < groups.length; i++) {
          if (i > 0) parts.push({ type: 'group', value: nm.group });
          parts.push({ type: 'integer', value: groups[i] });
        }
        if (text.fraction !== '') {
          parts.push({ type: 'decimal', value: nm.decimal });
          parts.push({ type: 'fraction', value: text.fraction });
        }
        if (state.notation === 'scientific' || state.notation === 'engineering') {
          parts.push({ type: 'exponentSeparator', value: nm.exponent });
          if (exponent < 0) parts.push({ type: 'exponentMinusSign', value: nm.minus });
          parts.push({ type: 'exponentInteger', value: String(MATH_ABS(exponent)) });
        }
        entry = null;
        if (state.notation === 'compact' && exponent > 0) {
          list = compactList(state);
          for (i = 0; i < list.length; i++) if (list[i][0] === exponent) entry = list[i][1];
          if (entry !== null && typeof entry === 'object') entry = entry[category] !== undefined ? entry[category] : entry.other;
        }
        return { parts: parts, category: category, valueCategory: valueCategory, zero: res.r.d === '', compact: entry };
      }
      function pushText(parts, type, value) {
        var last = parts.length > 0 ? parts[parts.length - 1] : null;
        if (value === '') return;
        if (type === 'literal' && last !== null && last.type === 'literal') last.value += value;
        else parts.push({ type: type, value: value });
      }
      var RE_SYMBOL_EDGE = /[$\u00a2-\u00a5\u058f\u060b\u09f2\u09f3\u09fb\u0af1\u0bf9\u0e3f\u17db\u20a0-\u20c0\ua838\ufdfc\ufe69\uff04\uffe0\uffe1\uffe5\uffe6\s]/;
      function currencyText(state) {
        var c = state.data.currencies, code = state.currency, text = code;
        if (state.currencyDisplay === 'symbol' || state.currencyDisplay === 'narrowSymbol') {
          if (c.symbols[code] !== undefined) text = c.symbols[code];
          if (state.currencyDisplay === 'narrowSymbol' && c.narrow[code] !== undefined) text = c.narrow[code];
        }
        return text;
      }
      // The parts of a number: the sign, the affixes of the pattern, the digits and the compact word.
      function numberParts(state, x, info) {
        var nm = state.data.numbers, numeric = formatNumeric(state, x), parts = [], sign = '', affixes, i, token, text, tokens, pieces, compact, name, names, digitsNext, k, unit;
        var negative = x.neg && x.k !== 2;
        if (info !== undefined) info.category = numeric.valueCategory;
        switch (state.signDisplay) {
          case 'auto': sign = negative ? '-' : ''; break;
          case 'always': sign = negative ? '-' : '+'; break;
          case 'exceptZero': sign = numeric.zero ? '' : negative ? '-' : '+'; break;
          case 'negative': sign = negative && !numeric.zero ? '-' : ''; break;
        }
        compact = [];
        if (numeric.compact !== null) {
          k = numeric.compact.indexOf('0');
          text = numeric.compact;
          tokens = [text.slice(0, k), text.slice(k + 1)];
          tokens.forEach(function (s, side) {
            var m2 = /^(\s*)([\s\S]*?)(\s*)$/.exec(s), out = [];
            if (m2[1] !== '') out.push({ type: 'literal', value: m2[1] });
            if (m2[2] !== '') out.push({ type: 'compact', value: m2[2] });
            if (m2[3] !== '') out.push({ type: 'literal', value: m2[3] });
            compact[side] = out;
          });
        }
        function addNumber() {
          var j;
          if (compact.length > 0) for (j = 0; j < compact[0].length; j++) pushText(parts, compact[0][j].type, compact[0][j].value);
          for (j = 0; j < numeric.parts.length; j++) pushText(parts, numeric.parts[j].type, numeric.parts[j].value);
          if (compact.length > 0) for (j = 0; j < compact[1].length; j++) pushText(parts, compact[1][j].type, compact[1][j].value);
        }
        if (state.style === 'currency' && state.currencyDisplay === 'name') {
          // The number and the name of the currency in the pattern of the locale.
          if (sign !== '') pushText(parts, sign === '-' ? 'minusSign' : 'plusSign', sign === '-' ? nm.minus : nm.plus);
          names = state.data.currencies.names[state.currency];
          name = names === undefined ? state.currency : typeof names === 'string' ? names : names[numeric.valueCategory === 'one' ? 0 : 1];
          pieces = nm.currencyName.split(/(\{[01]\})/);
          for (i = 0; i < pieces.length; i++) {
            if (pieces[i] === '{0}') addNumber();
            else if (pieces[i] === '{1}') pushText(parts, 'currency', name);
            else pushText(parts, 'literal', pieces[i]);
          }
          return parts;
        }
        // A unit's text goes around the sign and the number.
        unit = state.style === 'unit' ? unitPattern(state, numeric.valueCategory).split('{0}') : null;
        if (unit !== null) pushUnit(parts, unit[0]);
        // A compact word makes a negative number plain (the accounting form has no parentheses around it).
        affixes = sign === '-' && state.pattern.neg !== null && numeric.compact === null ? state.pattern.neg : state.pattern.pos;
        if (sign !== '' && affixes === state.pattern.pos) affixes = { prefix: [{ t: sign === '-' ? 'minus' : 'plus', v: '' }].concat(affixes.prefix), suffix: affixes.suffix };
        digitsNext = numeric.parts[0].type === 'integer';
        for (i = 0; i < affixes.prefix.length; i++) {
          token = affixes.prefix[i];
          text = affixToken(state, token, parts);
          if (token.t === 'currency' && i === affixes.prefix.length - 1 && digitsNext && !RE_SYMBOL_EDGE.test(text.charAt(text.length - 1))) pushText(parts, 'literal', '\u00a0');
        }
        addNumber();
        for (i = 0; i < affixes.suffix.length; i++) {
          token = affixes.suffix[i];
          if (token.t === 'currency' && i === 0 && digitsNext && !RE_SYMBOL_EDGE.test(currencyText(state).charAt(0))) pushText(parts, 'literal', '\u00a0');
          affixToken(state, token, parts);
        }
        if (unit !== null) pushUnit(parts, unit.slice(1).join('{0}'));
        return parts;
      }
      // One token of the affixes of a pattern put in the parts; its text.
      function affixToken(state, token, parts) {
        var nm = state.data.numbers, text;
        switch (token.t) {
          case 'minus': text = nm.minus; pushText(parts, 'minusSign', text); break;
          case 'plus': text = nm.plus; pushText(parts, 'plusSign', text); break;
          case 'percent': text = nm.percent; pushText(parts, state.notation === 'compact' ? 'unit' : 'percentSign', text); break;
          case 'currency': text = currencyText(state); pushText(parts, 'currency', text); break;
          default: text = token.v; pushText(parts, 'literal', text); break;
        }
        return text;
      }
      function formatNumberParts(state, value, info) {
        var x = toDecimal(value);
        // A percent is a hundredth: the digits are scaled up by two places before they are rounded.
        if (state.style === 'percent' && x.k === 0) x = scaleDecimal(x, 2);
        return numberParts(state, x, info);
      }
      function formatNumber(state, value) {
        var parts = formatNumberParts(state, value), out = '', i;
        for (i = 0; i < parts.length; i++) out += parts[i].value;
        return out;
      }

      // ---- NumberFormat
      var NF_STATE = new SAFE_WEAK_MAP();
      var NUMBER_WHO = 'Intl.NumberFormat';
      function nfState(object, method) {
        var state = WEAK_MAP_GET(NF_STATE, object);
        if (state === undefined) throw new TypeError('Method ' + NUMBER_WHO + '.prototype.' + method + ' called on incompatible receiver ' + String(object));
        return state;
      }
      function NumberFormat() {
        var self = new.target ? this : OBJECT_CREATE(NumberFormat.prototype);
        WEAK_MAP_SET(NF_STATE, self, createNumberState(arguments[0], arguments[1], NUMBER_WHO, false));
        BRAND_PLATFORM(self, 'Intl.NumberFormat');
        return self;
      }
      tag(NumberFormat, 'Intl.NumberFormat');
      hidden(NumberFormat, 'supportedLocalesOf', supportedLocalesOf);
      hidden(NumberFormat.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = nfState(this, 'resolvedOptions'), o = {}, type = state.roundingType;
        o.locale = state.locale;
        o.numberingSystem = 'latn';
        o.style = state.style;
        if (state.style === 'currency') {
          o.currency = state.currency;
          o.currencyDisplay = state.currencyDisplay;
          o.currencySign = state.currencySign;
        }
        if (state.style === 'unit') {
          o.unit = state.unit;
          o.unitDisplay = state.unitDisplay;
        }
        o.minimumIntegerDigits = state.mnid;
        if (type !== 'significant') {
          o.minimumFractionDigits = state.mnfd;
          o.maximumFractionDigits = state.mxfd;
        }
        if (type !== 'fraction') {
          o.minimumSignificantDigits = state.mnsd;
          o.maximumSignificantDigits = state.mxsd;
        }
        o.useGrouping = state.useGrouping;
        o.notation = state.notation;
        if (state.notation === 'compact') o.compactDisplay = state.compactDisplay;
        o.signDisplay = state.signDisplay;
        o.roundingIncrement = state.roundingIncrement;
        o.roundingMode = state.roundingMode;
        o.roundingPriority = state.roundingPriority;
        o.trailingZeroDisplay = state.trailingZeroDisplay;
        return o;
      });
      hidden(NumberFormat.prototype, 'formatToParts', function formatToParts(value) {
        return formatNumberParts(nfState(this, 'formatToParts'), value);
      });
      (function () {
        // format is a getter of a function bound to the format.
        var formatGetter = function () {
          var state = nfState(this, 'format');
          if (state.bound === null) state.bound = function (value) { return formatNumber(state, value); };
          return state.bound;
        };
        OBJECT_DEFINE_PROPERTY(formatGetter, 'name', { __proto__: null, value: 'get format' });
        OBJECT_DEFINE_PROPERTY(NumberFormat.prototype, 'format', { __proto__: null, get: formatGetter, configurable: true, enumerable: false });
      })();

      // Number.prototype.toLocaleString and BigInt.prototype.toLocaleString over the same formats (the format of the default locale is made once).
      var defaultNumberState;
      var NUMBER_VALUE_OF = UNCURRY(Number.prototype.valueOf), BIGINT_VALUE_OF = UNCURRY(BigInt.prototype.valueOf);
      function numberToLocale(value, locales, options) {
        var state;
        if (locales === undefined && options === undefined) {
          if (defaultNumberState === undefined) defaultNumberState = createNumberState(undefined, undefined, NUMBER_WHO, false);
          state = defaultNumberState;
        } else {
          state = createNumberState(locales, options, NUMBER_WHO, false);
        }
        return formatNumber(state, value);
      }
      hidden(Number.prototype, 'toLocaleString', function toLocaleString() {
        var value;
        try { value = NUMBER_VALUE_OF(this); } catch (e) { throw new TypeError("Number.prototype.toLocaleString works only on a number, and 'this' is not one"); }
        return numberToLocale(value, arguments[0], arguments[1]);
      });
      hidden(BigInt.prototype, 'toLocaleString', function toLocaleString() {
        var value;
        try { value = BIGINT_VALUE_OF(this); } catch (e) { throw new TypeError("BigInt.prototype.toLocaleString works only on a BigInt, and 'this' is not one"); }
        return numberToLocale(value, arguments[0], arguments[1]);
      });

      // ---- PluralRules
      var PR_STATE = new SAFE_WEAK_MAP();
      var PLURAL_WHO = 'Intl.PluralRules';
      function prState(object, method) {
        var state = WEAK_MAP_GET(PR_STATE, object);
        if (state === undefined) throw new TypeError('Method ' + PLURAL_WHO + '.prototype.' + method + ' called on incompatible receiver ' + String(object));
        return state;
      }
      // The plural category of a number under the rules of a language, after the number is rounded to the digits of the state.
      function pluralCategory(state, value) {
        var x = toDecimal(value), exponent, res, text;
        if (x.k !== 0) return 'other';
        exponent = computeExponent(state, x);
        res = roundToDigits(state, scaleDecimal(x, -exponent));
        text = digitsText(res, state.mnid);
        return state.data.plurals[state.type](pluralOperands(res, text, exponent, state.notation === 'compact' ? exponent : 0));
      }
      function PluralRules() {
        if (!new.target) throw new TypeError("Constructor Intl.PluralRules requires 'new'");
        WEAK_MAP_SET(PR_STATE, this, createNumberState(arguments[0], arguments[1], PLURAL_WHO, true));
        BRAND_PLATFORM(this, 'Intl.PluralRules');
        return this;
      }
      tag(PluralRules, 'Intl.PluralRules');
      hidden(PluralRules, 'supportedLocalesOf', supportedLocalesOf);
      hidden(PluralRules.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = prState(this, 'resolvedOptions'), o = {}, type = state.roundingType;
        o.locale = state.locale;
        o.type = state.type;
        o.notation = state.notation;
        if (state.notation === 'compact') o.compactDisplay = state.compactDisplay;
        o.minimumIntegerDigits = state.mnid;
        if (type === 'fraction') {
          o.minimumFractionDigits = state.mnfd;
          o.maximumFractionDigits = state.mxfd;
        } else {
          o.minimumSignificantDigits = state.mnsd;
          o.maximumSignificantDigits = state.mxsd;
        }
        o.pluralCategories = (state.type === 'ordinal' ? state.data.plurals.ordinalCategories : state.data.plurals.cardinalCategories).slice();
        o.roundingIncrement = state.roundingIncrement;
        o.roundingMode = state.roundingMode;
        o.roundingPriority = state.roundingPriority;
        o.trailingZeroDisplay = state.trailingZeroDisplay;
        return o;
      });
      hidden(PluralRules.prototype, 'select', function select(value) {
        var state = prState(this, 'select');
        return pluralCategory(state, +value);
      });
      hidden(PluralRules.prototype, 'selectRange', function selectRange(start, end) {
        var state = prState(this, 'selectRange'), a, b;
        if (start === undefined) throw new TypeError('Invalid startRange : undefined');
        if (end === undefined) throw new TypeError('Invalid endRange : undefined');
        a = +start;
        b = +end;
        if (a !== a) throw new RangeError('Invalid startRange : NaN');
        if (b !== b) throw new RangeError('Invalid endRange : NaN');
        // A language says how the categories of a range's ends make one; without that a range is 'other'.
        return state.data.plurals.range === undefined ? 'other' : state.data.plurals.range(pluralCategory(state, a), pluralCategory(state, b));
      });

      // ---- RelativeTimeFormat
      var RTF_STATE = new SAFE_WEAK_MAP();
      var RTF_WHO = 'Intl.RelativeTimeFormat';
      var RTF_UNITS = ['second', 'minute', 'hour', 'day', 'week', 'month', 'quarter', 'year'];
      function rtfState(object, method) {
        var state = WEAK_MAP_GET(RTF_STATE, object);
        if (state === undefined) throw new TypeError('Method ' + RTF_WHO + '.prototype.' + method + ' called on incompatible receiver ' + String(object));
        return state;
      }
      function RelativeTimeFormat() {
        var requested, options, resolved, numberingSystem, style, numeric, keys = [];
        if (!new.target) throw new TypeError("Constructor Intl.RelativeTimeFormat requires 'new'");
        requested = canonicalizeLocaleList(arguments[0]);
        if (arguments[1] === null) throw new TypeError(RTF_WHO + ' called on null or undefined');
        options = arguments[1] === undefined ? OBJECT_CREATE(null) : toObject(arguments[1]);
        getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', RTF_WHO);
        numberingSystem = getOption(options, 'numberingSystem', 'string', undefined, undefined, RTF_WHO);
        digitsTag(numberingSystem, 'numberingSystem');
        resolved = resolveLocale(requested, ['nu']);
        style = getOption(options, 'style', 'string', ['long', 'short', 'narrow'], 'long', RTF_WHO);
        numeric = getOption(options, 'numeric', 'string', ['always', 'auto'], 'always', RTF_WHO);
        if (resolved.keys.nu !== undefined && (numberingSystem === undefined || numberingSystem === resolved.keys.nu)) keys.push('nu-' + resolved.keys.nu);
        WEAK_MAP_SET(RTF_STATE, this, {
          data: resolved.data,
          locale: resolved.base + (keys.length > 0 ? '-u-' + keys.join('-') : ''),
          style: style,
          numeric: numeric,
          numbers: createNumberState(resolved.base, undefined, RTF_WHO, false)
        });
        BRAND_PLATFORM(this, 'Intl.RelativeTimeFormat');
        return this;
      }
      tag(RelativeTimeFormat, 'Intl.RelativeTimeFormat');
      hidden(RelativeTimeFormat, 'supportedLocalesOf', supportedLocalesOf);
      hidden(RelativeTimeFormat.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = rtfState(this, 'resolvedOptions');
        return { locale: state.locale, style: state.style, numeric: state.numeric, numberingSystem: 'latn' };
      });
      // The parts of a time relative to now: a word when numeric is auto and one stands for the number, else the number in the pattern of its unit.
      function relativeParts(state, value, unit, who) {
        var v = +value, hundredths, u = String(unit), singular = u.charAt(u.length - 1) === 's' ? u.slice(0, u.length - 1) : u, entry, key, negative, numeric = {}, nparts, pattern, pieces, parts = [], i, j;
        if (v !== v || v === Infinity || v === -Infinity) throw new RangeError(who + '() takes a finite number');
        if (RTF_UNITS.indexOf(singular) < 0) throw new RangeError(who + "() has no unit '" + u + "'");
        entry = state.data.relative[singular][state.style];
        negative = v < 0 || (v === 0 && 1 / v < 0);
        if (state.numeric === 'auto') {
          // A number within a hundredth of -2, -1, 0, 1 or 2 is one of those (the words of the days and the weeks are for them).
          hundredths = MATH_ABS(v) < 2.1 ? (v < 0 ? Math.ceil(v * 100 - 0.5) : MATH_FLOOR(v * 100 + 0.5)) : 1;
          key = hundredths % 100 === 0 ? String(hundredths / 100) : '';
          if (key !== '' && entry[4][key] !== undefined) return [{ type: 'literal', value: entry[4][key] }];
        }
        nparts = formatNumberParts(state.numbers, MATH_ABS(v), numeric);
        pattern = entry[(negative ? 2 : 0) + (numeric.category === 'one' ? 0 : 1)];
        pieces = pattern.split('{0}');
        for (i = 0; i < pieces.length; i++) {
          if (i > 0) for (j = 0; j < nparts.length; j++) { nparts[j].unit = singular; parts.push(nparts[j]); }
          pushText(parts, 'literal', pieces[i]);
        }
        return parts;
      }
      hidden(RelativeTimeFormat.prototype, 'format', function format(value, unit) {
        var parts = relativeParts(rtfState(this, 'format'), value, unit, RTF_WHO + '.prototype.format'), out = '', i;
        for (i = 0; i < parts.length; i++) out += parts[i].value;
        return out;
      });
      hidden(RelativeTimeFormat.prototype, 'formatToParts', function formatToParts(value, unit) {
        return relativeParts(rtfState(this, 'formatToParts'), value, unit, RTF_WHO + '.prototype.formatToParts');
      });

      // ---- ListFormat
      var LF_STATE = new SAFE_WEAK_MAP();
      var LIST_WHO = 'Intl.ListFormat';
      function lfState(object, method) {
        var state = WEAK_MAP_GET(LF_STATE, object);
        if (state === undefined) throw new TypeError('Method ' + LIST_WHO + '.prototype.' + method + ' called on incompatible receiver ' + String(object));
        return state;
      }
      function ListFormat() {
        var requested, options, resolved, type, style;
        if (!new.target) throw new TypeError("Constructor Intl.ListFormat requires 'new'");
        requested = canonicalizeLocaleList(arguments[0]);
        options = arguments[1] === undefined ? OBJECT_CREATE(null) : toObject(arguments[1]);
        getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', LIST_WHO);
        resolved = resolveLocale(requested, []);
        type = getOption(options, 'type', 'string', ['conjunction', 'disjunction', 'unit'], 'conjunction', LIST_WHO);
        style = getOption(options, 'style', 'string', ['long', 'short', 'narrow'], 'long', LIST_WHO);
        WEAK_MAP_SET(LF_STATE, this, { data: resolved.data, locale: resolved.base, type: type, style: style });
        BRAND_PLATFORM(this, 'Intl.ListFormat');
        return this;
      }
      tag(ListFormat, 'Intl.ListFormat');
      hidden(ListFormat, 'supportedLocalesOf', supportedLocalesOf);
      hidden(ListFormat.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = lfState(this, 'resolvedOptions');
        return { locale: state.locale, type: state.type, style: state.style };
      });
      // The parts of a pattern of two places filled with the parts that stand before and after.
      function joinParts(pattern, before, after) {
        var out = [], i = pattern.indexOf('{0}'), j = pattern.indexOf('{1}');
        pushText(out, 'literal', pattern.slice(0, i));
        before.forEach(function (p) { out.push(p); });
        pushText(out, 'literal', pattern.slice(i + 3, j));
        after.forEach(function (p) { out.push(p); });
        pushText(out, 'literal', pattern.slice(j + 3));
        return out;
      }
      function listParts(state, list) {
        var items = [], lists = state.data.list, patterns, i, parts, next, pattern;
        if (list !== undefined) {
          if (list === null || typeof list[Symbol.iterator] !== 'function') throw new TypeError(LIST_WHO + ' takes a list that can be iterated');
          for (var item of list) {
            if (typeof item !== 'string') throw new TypeError('Iterable yielded ' + String(item) + ' which is not a string');
            items.push(item);
          }
        }
        if (items.length === 0) return [];
        patterns = lists[state.type][state.style];
        parts = [{ type: 'element', value: items[items.length - 1] }];
        for (i = items.length - 2; i >= 0; i--) {
          pattern = patterns[items.length === 2 ? 0 : i === items.length - 2 ? 2 : 1];
          // Some languages change the word of the last join by how the item after it begins.
          next = items[i + 1];
          if (lists.adjust !== undefined && i === items.length - 2) pattern = lists.adjust(state.type, pattern, next);
          parts = joinParts(pattern, [{ type: 'element', value: items[i] }], parts);
        }
        return parts;
      }
      hidden(ListFormat.prototype, 'format', function format(list) {
        var parts = listParts(lfState(this, 'format'), list), out = '', i;
        for (i = 0; i < parts.length; i++) out += parts[i].value;
        return out;
      });
      hidden(ListFormat.prototype, 'formatToParts', function formatToParts(list) {
        return listParts(lfState(this, 'formatToParts'), list);
      });

      // ---- Locale
      // The likely script and region of a language: what maximize adds and minimize takes away.
      var LIKELY = {
        __proto__: null,
        ar: 'Arab-EG', bn: 'Beng-BD', cs: 'Latn-CZ', da: 'Latn-DK', de: 'Latn-DE', el: 'Grek-GR', en: 'Latn-US', es: 'Latn-ES', fa: 'Arab-IR',
        fi: 'Latn-FI', fr: 'Latn-FR', he: 'Hebr-IL', hi: 'Deva-IN', hu: 'Latn-HU', id: 'Latn-ID', it: 'Latn-IT', ja: 'Jpan-JP', ko: 'Kore-KR',
        nl: 'Latn-NL', no: 'Latn-NO', pl: 'Latn-PL', pt: 'Latn-BR', ro: 'Latn-RO', ru: 'Cyrl-RU', sr: 'Cyrl-RS', sv: 'Latn-SE', th: 'Thai-TH', tr: 'Latn-TR',
        uk: 'Cyrl-UA', vi: 'Latn-VN', zh: 'Hans-CN'
      };
      var KEY_OF = { calendar: 'ca', collation: 'co', hourCycle: 'hc', caseFirst: 'kf', numeric: 'kn', numberingSystem: 'nu' };
      function localeState(object, method) {
        var state = WEAK_MAP_GET(LOCALE_STATE, object);
        if (state === undefined) throw new TypeError('Method Intl.Locale.prototype.' + method + ' called on incompatible receiver ' + String(object));
        return state;
      }
      // The parts of a canonical tag: the language, the script, the region, the variants, the keywords of -u- and the rest of the extensions.
      function localeParts(tag) {
        var parts = tag.split('-'), i = 1, out = { language: parts[0], script: '', region: '', variants: [], keys: {}, rest: [] }, key, j;
        if (i < parts.length && parts[i].length === 4 && !isDigit(parts[i].charAt(0))) out.script = parts[i++];
        if (i < parts.length && (parts[i].length === 2 || (parts[i].length === 3 && isDigit(parts[i].charAt(0))))) out.region = parts[i++];
        while (i < parts.length && parts[i].length > 1) out.variants.push(parts[i++]);
        while (i < parts.length) {
          if (parts[i] === 'u') {
            key = null;
            for (i++; i < parts.length && parts[i].length > 1; i++) {
              if (parts[i].length === 2) { key = parts[i]; out.keys[key] = ''; }
              else if (key !== null) out.keys[key] += (out.keys[key] === '' ? '' : '-') + parts[i];
            }
          } else {
            j = i++;
            while (i < parts.length && (parts[j] === 'x' || parts[i].length > 1)) i++;
            out.rest = out.rest.concat(parts.slice(j, i));
          }
        }
        return out;
      }
      function joinLocale(p) {
        var out = [p.language], keys = OBJECT_KEYS(p.keys).sort();
        if (p.script) out.push(p.script);
        if (p.region) out.push(p.region);
        out = out.concat(p.variants);
        if (keys.length > 0) {
          out.push('u');
          keys.forEach(function (k) {
            out.push(k);
            if (p.keys[k] !== '' && p.keys[k] !== 'true') out.push(p.keys[k]);
          });
        }
        return out.concat(p.rest).join('-');
      }
      function Locale(tagValue) {
        var options, tag, p, value;
        if (!new.target) throw new TypeError("Constructor Intl.Locale requires 'new'");
        if (typeof tagValue !== 'string' && (typeof tagValue !== 'object' || tagValue === null)) throw new TypeError('First argument to Intl.Locale constructor can\'t be empty or missing');
        value = WEAK_MAP_GET(LOCALE_STATE, tagValue);
        tag = canonicalizeTag(value !== undefined ? joinLocale(value) : String(tagValue));
        p = localeParts(tag);
        options = arguments[1] === undefined ? OBJECT_CREATE(null) : toObject(arguments[1]);
        value = getOption(options, 'language', 'string', undefined, undefined, 'Intl.Locale');
        if (value !== undefined) {
          if (!RE_LANGUAGE.test(value.toLowerCase())) throw new RangeError('Invalid language: ' + value);
          p.language = value.toLowerCase();
        }
        value = getOption(options, 'script', 'string', undefined, undefined, 'Intl.Locale');
        if (value !== undefined) {
          if (!RE_SCRIPT.test(value.toLowerCase())) throw new RangeError('Invalid script: ' + value);
          p.script = value.charAt(0).toUpperCase() + value.slice(1).toLowerCase();
        }
        value = getOption(options, 'region', 'string', undefined, undefined, 'Intl.Locale');
        if (value !== undefined) {
          if (!RE_REGION.test(value.toLowerCase())) throw new RangeError('Invalid region: ' + value);
          p.region = value.toUpperCase();
        }
        ['calendar', 'collation', 'hourCycle', 'caseFirst', 'numeric', 'numberingSystem'].forEach(function (name) {
          var option = getOption(options, name, name === 'numeric' ? 'boolean' : 'string',
            name === 'hourCycle' ? ['h11', 'h12', 'h23', 'h24'] : name === 'caseFirst' ? ['upper', 'lower', 'false'] : undefined, undefined, 'Intl.Locale');
          if (option === undefined) return;
          option = String(option);
          if (!/^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$|^h(11|12|23|24)$/i.test(option)) throw new RangeError('Invalid ' + name + ': ' + option);
          p.keys[KEY_OF[name]] = option.toLowerCase();
        });
        WEAK_MAP_SET(LOCALE_STATE, this, p);
        BRAND_PLATFORM(this, 'Intl.Locale');
        return this;
      }
      tag(Locale, 'Intl.Locale');
      function localeGetter(name, value) {
        var getter = function () { return value(localeState(this, name)); };
        OBJECT_DEFINE_PROPERTY(getter, 'name', { __proto__: null, value: 'get ' + name });
        OBJECT_DEFINE_PROPERTY(Locale.prototype, name, { __proto__: null, get: getter, configurable: true, enumerable: false });
      }
      localeGetter('language', function (p) { return p.language; });
      localeGetter('script', function (p) { return p.script || undefined; });
      localeGetter('region', function (p) { return p.region || undefined; });
      localeGetter('variants', function (p) { return p.variants.length > 0 ? p.variants.join('-') : undefined; });
      localeGetter('baseName', function (p) { return joinLocale({ language: p.language, script: p.script, region: p.region, variants: p.variants, keys: {}, rest: [] }); });
      localeGetter('calendar', function (p) { return p.keys.ca; });
      localeGetter('collation', function (p) { return p.keys.co; });
      localeGetter('hourCycle', function (p) { return p.keys.hc; });
      localeGetter('caseFirst', function (p) { return p.keys.kf; });
      localeGetter('numeric', function (p) { return p.keys.kn === '' || p.keys.kn === 'true'; });
      localeGetter('numberingSystem', function (p) { return p.keys.nu; });
      hidden(Locale.prototype, 'toString', function toString() { return joinLocale(localeState(this, 'toString')); });
      // The likely script and region of the parts, filled in where they are missing.
      function maximized(p) {
        var likely = LIKELY[p.language], script, region;
        if (likely === undefined) return p;
        script = likely.split('-')[0];
        region = likely.split('-')[1];
        // Chinese is written in the traditional script where it is so written.
        if (p.language === 'zh' && (p.region === 'TW' || p.region === 'HK' || p.region === 'MO')) script = 'Hant';
        if (p.language === 'zh' && p.script === 'Hant') region = 'TW';
        return { language: p.language, script: p.script || script, region: p.region || region, variants: p.variants, keys: p.keys, rest: p.rest };
      }
      hidden(Locale.prototype, 'maximize', function maximize() { return new Locale(joinLocale(maximized(localeState(this, 'maximize')))); });
      hidden(Locale.prototype, 'minimize', function minimize() {
        var p = localeState(this, 'minimize'), full = maximized(p), bare, tries, i, t;
        bare = { language: p.language, script: '', region: '', variants: p.variants, keys: p.keys, rest: p.rest };
        tries = [bare, { language: p.language, script: '', region: full.region, variants: p.variants, keys: p.keys, rest: p.rest },
          { language: p.language, script: full.script, region: '', variants: p.variants, keys: p.keys, rest: p.rest }];
        for (i = 0; i < tries.length; i++) {
          t = maximized(tries[i]);
          if (t.script === full.script && t.region === full.region) return new Locale(joinLocale(tries[i]));
        }
        return new Locale(joinLocale(full));
      });

      // ---- Collator (and String.prototype.localeCompare), over the engine's collation (base/collate.c)
      var COLLATOR_STATE = new SAFE_WEAK_MAP();
      var COLLATOR_WHO = 'Intl.Collator';
      var SENSITIVITIES = ['base', 'accent', 'case', 'variant'];
      var CASE_FIRSTS = ['false', 'upper', 'lower'];
      function collatorState(object, method) {
        var state = WEAK_MAP_GET(COLLATOR_STATE, object);
        if (state === undefined) {
          throw new TypeError('Method ' + method + ' called on incompatible receiver ' +
            (object !== null && (typeof object === 'object' || typeof object === 'function') ? '#<Object>' : String(object)));
        }
        return state;
      }
      // A string option of a collator: one of values, or fallback when it is not given.
      function collatorOption(options, property, values, fallback) {
        var value = options[property];
        if (value === undefined) return fallback;
        value = `${value}`;
        if (values.indexOf(value) < 0) throw new RangeError('Value ' + value + ' out of range for ' + COLLATOR_WHO + ' options property ' + property);
        return value;
      }
      // What a collator of the locales and options given compares by, read in the order of the standard.
      function createCollatorState(locales, options) {
        var requested = canonicalizeLocaleList(locales), usage, collation, numeric, caseFirst, sensitivity, ignorePunctuation, resolved, keys = [], extension, language, order = 0;
        if (options === null) throw new TypeError(COLLATOR_WHO + ' called on null or undefined');
        options = options === undefined ? OBJECT_CREATE(null) : toObject(options);
        usage = collatorOption(options, 'usage', ['sort', 'search'], 'sort');
        collatorOption(options, 'localeMatcher', ['lookup', 'best fit'], 'best fit');
        collation = options.collation;
        if (collation !== undefined && !/^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i.test(collation = `${collation}`)) {
          throw new RangeError('Value ' + collation + ' out of range for ' + COLLATOR_WHO + ' options property collation');
        }
        numeric = options.numeric;
        if (numeric !== undefined) numeric = !!numeric;
        caseFirst = collatorOption(options, 'caseFirst', CASE_FIRSTS, undefined);
        sensitivity = collatorOption(options, 'sensitivity', SENSITIVITIES, 'variant');
        ignorePunctuation = !!options.ignorePunctuation;
        resolved = resolveLocale(requested, ['kf', 'kn']);
        // An extension's keyword stays in the locale when no option said otherwise.
        extension = resolved.keys.kf;
        if (extension !== undefined) {
          if (caseFirst === undefined || caseFirst === extension) keys.push('kf-' + extension);
          if (caseFirst === undefined) caseFirst = extension;
        }
        extension = resolved.keys.kn;
        if (extension !== undefined) {
          extension = extension !== 'false';
          if (numeric === undefined || numeric === extension) keys.push(extension ? 'kn' : 'kn-false');
          if (numeric === undefined) numeric = extension;
        }
        if (numeric === undefined) numeric = false;
        if (caseFirst === undefined) caseFirst = 'false';
        language = splitTag(resolved.base).language;
        if (language === 'es') order = 1;
        else if (language === 'ja') order = 2;
        else if (language === 'zh') order = 3;
        else if (language === 'de' && usage === 'search') order = 4;
        return {
          locale: resolved.base + (keys.length > 0 ? '-u-' + keys.join('-') : ''),
          usage: usage,
          sensitivity: sensitivity,
          ignorePunctuation: ignorePunctuation,
          numeric: numeric,
          caseFirst: caseFirst,
          strength: SENSITIVITIES.indexOf(sensitivity),
          caseCode: CASE_FIRSTS.indexOf(caseFirst),
          language: order,
          flags: (numeric ? 1 : 0) | (ignorePunctuation ? 2 : 0),
          bound: null
        };
      }
      function collate(state, a, b) {
        return native.collate(a, b, state.strength, state.caseCode, state.language, state.flags);
      }
      function Collator() {
        var self = new.target ? this : OBJECT_CREATE(Collator.prototype);
        WEAK_MAP_SET(COLLATOR_STATE, self, createCollatorState(arguments[0], arguments[1]));
        BRAND_PLATFORM(self, COLLATOR_WHO);
        return self;
      }
      tag(Collator, COLLATOR_WHO);
      hidden(Collator, 'supportedLocalesOf', supportedLocalesOf);
      hidden(Collator.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = collatorState(this, COLLATOR_WHO + '.prototype.resolvedOptions');
        return { locale: state.locale, usage: state.usage, sensitivity: state.sensitivity, ignorePunctuation: state.ignorePunctuation,
          collation: 'default', numeric: state.numeric, caseFirst: state.caseFirst };
      });
      (function () {
        // compare is a getter of a function bound to the collator (so that it can be handed to sort).
        var compareGetter = function () {
          var state = collatorState(this, 'get ' + COLLATOR_WHO + '.prototype.compare');
          if (state.bound === null) state.bound = function (x, y) { return collate(state, `${x}`, `${y}`); };
          return state.bound;
        };
        OBJECT_DEFINE_PROPERTY(compareGetter, 'name', { __proto__: null, value: 'get compare' });
        OBJECT_DEFINE_PROPERTY(Collator.prototype, 'compare', { __proto__: null, get: compareGetter, configurable: true, enumerable: false });
      })();
      // localeCompare: the collator of no arguments is made once, and the last one of a locale string alone is kept (options may run getters).
      var defaultCollatorState, lastCollatorLocale, lastCollatorState;
      var STRING_METHODS = {
        localeCompare(that) {
          'use strict';
          var string, other, locales = arguments[1], options = arguments[2], state;
          if (this === undefined || this === null) throw new TypeError('String.prototype.localeCompare called on null or undefined');
          string = `${this}`;
          other = `${that}`;
          if (locales === undefined && options === undefined) {
            if (defaultCollatorState === undefined) defaultCollatorState = createCollatorState(undefined, undefined);
            state = defaultCollatorState;
          } else if (options === undefined && typeof locales === 'string') {
            if (locales !== lastCollatorLocale) {
              lastCollatorState = createCollatorState(locales, undefined);
              lastCollatorLocale = locales;
            }
            state = lastCollatorState;
          } else {
            state = createCollatorState(locales, options);
          }
          return collate(state, string, other);
        }
      };
      hidden(String.prototype, 'localeCompare', STRING_METHODS.localeCompare);

      // ---- Segmenter (grapheme clusters, words and sentences, over the engine's rules: text/segment.c)
      var SEGMENTER_STATE = new SAFE_WEAK_MAP(), SEGMENTS_STATE = new SAFE_WEAK_MAP(), SEGMENT_ITERATOR_STATE = new SAFE_WEAK_MAP();
      var SEGMENTER_WHO = 'Intl.Segmenter';
      var GRANULARITIES = ['grapheme', 'word', 'sentence'];
      // The boundaries asked of the engine at once: a few for the first ones, then twice as many each time, up to the most it gives.
      var SEGMENTS_FIRST = 32, SEGMENTS_MOST = 1024;
      var SEGMENT_SLICE = UNCURRY(String.prototype.slice), SEGMENT_PUSH = UNCURRY(Array.prototype.push);
      function incompatible(method, object) {
        return new TypeError('Method ' + method + ' called on incompatible receiver ' +
          (object !== null && (typeof object === 'object' || typeof object === 'function') ? '#<Object>' : String(object)));
      }
      function segmenterState(object, method) {
        var state = WEAK_MAP_GET(SEGMENTER_STATE, object);
        if (state === undefined) throw incompatible(SEGMENTER_WHO + '.prototype.' + method, object);
        return state;
      }
      function Segmenter() {
        var requested, options, granularity, resolved;
        if (!new.target) throw new TypeError("Constructor Intl.Segmenter requires 'new'");
        requested = canonicalizeLocaleList(arguments[0]);
        options = arguments[1];
        if (options === undefined) options = OBJECT_CREATE(null);
        else if (options === null || (typeof options !== 'object' && typeof options !== 'function')) {
          throw new TypeError(SEGMENTER_WHO + ' takes an object of options');
        }
        getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', SEGMENTER_WHO);
        granularity = options.granularity;
        if (granularity === undefined) granularity = 'grapheme';
        granularity = `${granularity}`;
        if (GRANULARITIES.indexOf(granularity) < 0) {
          throw new RangeError('Value ' + granularity + ' out of range for ' + SEGMENTER_WHO + ' options property granularity');
        }
        resolved = resolveLocale(requested, []);
        // The boundaries of the last text are kept: a page that asks segment() again for it does not divide it from the start.
        WEAK_MAP_SET(SEGMENTER_STATE, this, { locale: resolved.base, granularity: granularity, kind: GRANULARITIES.indexOf(granularity), last: null });
        BRAND_PLATFORM(this, SEGMENTER_WHO);
        return this;
      }
      // Asks the engine for more of a text's boundaries, until one is past index or the text's end.
      function segmentsUpTo(boundaries, index) {
        var ends = boundaries.ends, from, found, i;
        while (!boundaries.done && (ends.length === 0 || (ends[ends.length - 1] >>> 1) <= index)) {
          from = ends.length === 0 ? 0 : ends[ends.length - 1] >>> 1;
          found = native.segmentEnds(boundaries.string, from, boundaries.kind, boundaries.batch);
          for (i = 0; i < found.length; i++) SEGMENT_PUSH(ends, found[i]);
          if (boundaries.batch < SEGMENTS_MOST) boundaries.batch *= 2;
          if (found.length === 0 || (ends[ends.length - 1] >>> 1) >= boundaries.string.length) boundaries.done = true;
        }
      }
      // The segment of a text that is the at-th one, as the object a page gets.
      function segmentData(boundaries, at) {
        var ends = boundaries.ends, start = at === 0 ? 0 : ends[at - 1] >>> 1, data;
        data = { segment: SEGMENT_SLICE(boundaries.string, start, ends[at] >>> 1), index: start, input: boundaries.string };
        if (boundaries.kind === 1) data.isWordLike = (ends[at] & 1) === 1;
        return data;
      }
      var SegmentsPrototype = OBJECT_CREATE(Object.prototype);
      var SegmentIteratorPrototype = OBJECT_CREATE(Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]())));
      var SEGMENTS_METHODS = {
        containing(index) {
          'use strict';
          var boundaries = WEAK_MAP_GET(SEGMENTS_STATE, this), n, low, high, middle;
          if (boundaries === undefined) throw incompatible('%Segments.prototype%.containing', this);
          n = +index;
          if (n !== n) n = 0;
          n = n < 0 ? -MATH_FLOOR(-n) : MATH_FLOOR(n);
          if (n < 0 || n >= boundaries.string.length) return undefined;
          segmentsUpTo(boundaries, n);
          low = 0;
          high = boundaries.ends.length - 1;
          while (low < high) {
            middle = (low + high) >>> 1;
            if ((boundaries.ends[middle] >>> 1) <= n) low = middle + 1;
            else high = middle;
          }
          return segmentData(boundaries, low);
        }
      };
      var SEGMENT_ITERATOR_METHODS = {
        next() {
          'use strict';
          var state = WEAK_MAP_GET(SEGMENT_ITERATOR_STATE, this), boundaries, start;
          if (state === undefined) throw incompatible('%SegmentIteratorPrototype%.next', this);
          boundaries = state.boundaries;
          start = state.at === 0 ? 0 : boundaries.ends[state.at - 1] >>> 1;
          if (start >= boundaries.string.length) return { value: undefined, done: true };
          segmentsUpTo(boundaries, start);
          return { value: segmentData(boundaries, state.at++), done: false };
        }
      };
      hidden(SegmentsPrototype, 'containing', SEGMENTS_METHODS.containing);
      hidden(SegmentsPrototype, Symbol.iterator, ({
        [Symbol.iterator]() {
          'use strict';
          var boundaries = WEAK_MAP_GET(SEGMENTS_STATE, this), iterator;
          if (boundaries === undefined) throw incompatible('%Segments.prototype%[Symbol.iterator]', this);
          iterator = OBJECT_CREATE(SegmentIteratorPrototype);
          WEAK_MAP_SET(SEGMENT_ITERATOR_STATE, iterator, { boundaries: boundaries, at: 0 });
          return iterator;
        }
      })[Symbol.iterator]);
      hidden(SegmentIteratorPrototype, 'next', SEGMENT_ITERATOR_METHODS.next);
      OBJECT_DEFINE_PROPERTY(SegmentIteratorPrototype, Symbol.toStringTag, { __proto__: null, value: 'Segmenter String Iterator', configurable: true });
      tag(Segmenter, SEGMENTER_WHO);
      hidden(Segmenter, 'supportedLocalesOf', supportedLocalesOf);
      hidden(Segmenter.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = segmenterState(this, 'resolvedOptions');
        return { locale: state.locale, granularity: state.granularity };
      });
      hidden(Segmenter.prototype, 'segment', ({
        segment(input) {
          'use strict';
          var state = segmenterState(this, 'segment'), string = `${input}`, segments;
          if (state.last === null || state.last.string !== string) {
            state.last = { string: string, kind: state.kind, ends: [], done: string.length === 0, batch: SEGMENTS_FIRST };
          }
          segments = OBJECT_CREATE(SegmentsPrototype);
          WEAK_MAP_SET(SEGMENTS_STATE, segments, state.last);
          return segments;
        }
      }).segment);

      // ---- v8BreakIterator (not of the standard: Chromium's older walk over a text's boundaries, which pages still look for; its
      // five methods are getters that give a function of the iterator's own, the same each time)
      var BREAKER_STATE = new SAFE_WEAK_MAP(), BREAKER_WHO = 'Intl.v8BreakIterator';
      var BREAKER_TYPES = ['character', 'word', 'sentence', 'line'];
      var BREAKER_IDEOGRAPH = /[\p{Script=Han}\p{Script=Hiragana}\p{Script=Katakana}]/u, BREAKER_NUMBER = /\p{Nd}$/u;
      var BREAKER_END = /[.?!\u2024\u3002\uff01\uff0e\uff1f\uff61]/, BREAKER_TEST = UNCURRY(RegExp.prototype.test);
      // What kind of a segment ends where the iterator stands.
      function breakTypeOf(state) {
        var ends = state.boundaries.ends, text, like;
        if (state.at === 0) return 'none';
        like = (ends[state.at - 1] & 1) === 1;
        if (state.type === 'line') return like ? 'number' : 'none';
        if (state.type === 'character' || (state.type === 'word' && !like)) return 'none';
        text = SEGMENT_SLICE(state.boundaries.string, state.at === 1 ? 0 : ends[state.at - 2] >>> 1, ends[state.at - 1] >>> 1);
        if (state.type === 'sentence') return BREAKER_TEST(BREAKER_END, text) ? 'none' : 'number';
        if (BREAKER_TEST(BREAKER_IDEOGRAPH, text)) return 'ideo';
        return BREAKER_TEST(BREAKER_NUMBER, text) ? 'number' : 'letter';
      }
      function adoptBreakerText(state, string) {
        state.boundaries = { string: string, kind: state.kind, ends: [], done: string.length === 0, batch: SEGMENTS_FIRST };
        state.at = 0;
      }
      function breakerPlace(state) { return state.at === 0 ? 0 : state.boundaries.ends[state.at - 1] >>> 1; }
      var BREAKER_METHODS = {
        __proto__: null,
        adoptText: function (state) { return (text) => { adoptBreakerText(state, `${text}`); }; },
        first: function (state) { return () => { state.at = 0; return 0; }; },
        next: function (state) {
          return () => {
            var place = breakerPlace(state);
            if (place >= state.boundaries.string.length) return -1;
            segmentsUpTo(state.boundaries, place);
            state.at++;
            return breakerPlace(state);
          };
        },
        current: function (state) { return () => breakerPlace(state); },
        breakType: function (state) { return () => breakTypeOf(state); }
      };
      function breakerState(object, method) {
        var state = WEAK_MAP_GET(BREAKER_STATE, object);
        if (state === undefined) throw incompatible(method, object);
        return state;
      }
      function v8BreakIterator() {
        var self = new.target ? this : OBJECT_CREATE(v8BreakIterator.prototype), requested = canonicalizeLocaleList(arguments[0]);
        var options = arguments[1], type, state;
        if (options === null) throw new TypeError(BREAKER_WHO + ' called on null or undefined');
        options = options === undefined ? OBJECT_CREATE(null) : Object(options);
        getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', BREAKER_WHO);
        type = getOption(options, 'type', 'string', BREAKER_TYPES, 'word', BREAKER_WHO);
        state = { locale: resolveLocale(requested, []).base, type: type, kind: BREAKER_TYPES.indexOf(type), boundaries: null, at: 0, methods: OBJECT_CREATE(null) };
        adoptBreakerText(state, '');
        WEAK_MAP_SET(BREAKER_STATE, self, state);
        return self;
      }
      tag(v8BreakIterator, 'Object');
      hidden(v8BreakIterator, 'supportedLocalesOf', supportedLocalesOf);
      hidden(v8BreakIterator.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = breakerState(this, BREAKER_WHO + '.prototype.resolvedOptions');
        return { locale: state.locale, type: state.type };
      });
      OBJECT_KEYS(BREAKER_METHODS).forEach(function (name) {
        OBJECT_DEFINE_PROPERTY(v8BreakIterator.prototype, name, {
          __proto__: null,
          get: function () {
            var state = breakerState(this, 'get ' + BREAKER_WHO + '.prototype.' + name);
            if (state.methods[name] === undefined) state.methods[name] = BREAKER_METHODS[name](state);
            return state.methods[name];
          },
          enumerable: false,
          configurable: true
        });
      });

      [['DateTimeFormat', DateTimeFormat], ['NumberFormat', NumberFormat], ['Collator', Collator], ['PluralRules', PluralRules],
        ['RelativeTimeFormat', RelativeTimeFormat], ['ListFormat', ListFormat], ['Locale', Locale], ['Segmenter', Segmenter]].forEach(function (p) {
        hidden(Intl_, p[0], p[1]);
      });
      // A constructor whose name starts with a small letter, which hidden would make a method.
      REFLECT_DEFINE_PROPERTY_AS_IS(Intl_, 'v8BreakIterator', { __proto__: null, value: v8BreakIterator, writable: true, configurable: true, enumerable: false });
      hidden(Intl_, 'getCanonicalLocales', function getCanonicalLocales(locales) { return canonicalizeLocaleList(locales); });
      // The currencies of the standard's list (ISO 4217 codes).
      var CURRENCIES = 'AED AFN ALL AMD ANG AOA ARS AUD AWG AZN BAM BBD BDT BGN BHD BIF BMD BND BOB BRL BSD BTN BWP BYN BZD CAD CDF CHF CLP CNY ' +
        'COP CRC CUC CUP CVE CZK DJF DKK DOP DZD EGP ERN ETB EUR FJD FKP GBP GEL GHS GIP GMD GNF GTQ GYD HKD HNL HRK HTG HUF IDR ' +
        'ILS INR IQD IRR ISK JMD JOD JPY KES KGS KHR KMF KPW KRW KWD KYD KZT LAK LBP LKR LRD LSL LYD MAD MDL MGA MKD MMK MNT MOP ' +
        'MRU MUR MVR MWK MXN MYR MZN NAD NGN NIO NOK NPR NZD OMR PAB PEN PGK PHP PKR PLN PYG QAR RON RSD RUB RWF SAR SBD SCR SDG ' +
        'SEK SGD SHP SLL SOS SRD SSP STN SVC SYP SZL THB TJS TMT TND TOP TRY TTD TWD TZS UAH UGX USD UYU UZS VES VND VUV WST XAF ' +
        'XCD XDR XOF XPF XSU YER ZAR ZMW ZWL';
      hidden(Intl_, 'supportedValuesOf', function supportedValuesOf(key) {
        var zones;
        key = String(key);
        switch (key) {
          case 'calendar': return ['gregory'];
          case 'collation': return [];
          case 'currency': return CURRENCIES.split(' ');
          case 'numberingSystem': return ['latn'];
          case 'timeZone':
            // The zones of the table (the two it keeps for UTC are UTC), UTC and the system's own.
            zones = OBJECT_KEYS(zoneData().zones).filter(function (z) { return z !== 'Etc/UTC' && z !== 'Etc/GMT'; });
            zones.push('UTC');
            if (zones.indexOf(localZone()) < 0) zones.push(localZone());
            return zones.sort();
          case 'unit': return UNITS.slice();
        }
        throw new RangeError('\'' + key + '\' is not a key Intl.supportedValuesOf knows');
      });
      OBJECT_DEFINE_PROPERTY(Intl_, Symbol.toStringTag, { value: 'Intl', configurable: true });
      hidden(g, 'Intl', Intl_);
    })();
  }
