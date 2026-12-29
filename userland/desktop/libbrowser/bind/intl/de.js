// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The locale data of German, which bind/prelude/intl.js reads (see en.js for the form).
({
  regions: 'AT BE CH DE IT LI LU',
  hourCycle: 'h23',
  hourCycle12: 'h12',
  hourCycle24: 'h23',
  dates: {
    months: {
      long: ['Januar', 'Februar', 'März', 'April', 'Mai', 'Juni', 'Juli', 'August', 'September', 'Oktober', 'November', 'Dezember'],
      short: ['Jan.', 'Feb.', 'März', 'Apr.', 'Mai', 'Juni', 'Juli', 'Aug.', 'Sept.', 'Okt.', 'Nov.', 'Dez.'],
      // A month named alone.
      alone: ['Jan', 'Feb', 'Mär', 'Apr', 'Mai', 'Jun', 'Jul', 'Aug', 'Sep', 'Okt', 'Nov', 'Dez'],
      narrow: ['J', 'F', 'M', 'A', 'M', 'J', 'J', 'A', 'S', 'O', 'N', 'D']
    },
    weekdays: {
      long: ['Sonntag', 'Montag', 'Dienstag', 'Mittwoch', 'Donnerstag', 'Freitag', 'Samstag'],
      short: ['So.', 'Mo.', 'Di.', 'Mi.', 'Do.', 'Fr.', 'Sa.'],
      narrow: ['S', 'M', 'D', 'M', 'D', 'F', 'S']
    },
    dayPeriods: { am: 'AM', pm: 'PM' },
    eras: { long: ['v. Chr.', 'n. Chr.'], short: ['v. Chr.', 'n. Chr.'], narrow: ['v. Chr.', 'n. Chr.'] },
    dateStyles: { full: 'EEEE, d. MMMM y', long: 'd. MMMM y', medium: 'dd.MM.y', short: 'dd.MM.yy' },
    timeStyles: { full: 'HH:mm:ss zzzz', long: 'HH:mm:ss z', medium: 'HH:mm:ss', short: 'HH:mm' },
    dateTime: { full: "{1} 'um' {0}", long: "{1} 'um' {0}", medium: '{1}, {0}', short: '{1}, {0}' },
    skeletons: {
      G: 'G', y: 'y', M: 'L', E: 'ccc', d: 'd',
      Gy: 'y G', GyMd: 'd.M.y G', GyMMM: 'MMM y G', GyMMMd: 'd. MMM y G', GyMMMEd: 'E, d. MMM y G',
      yM: 'M.y', yMd: 'd.M.y', yMEd: 'E, d.M.y', yMMM: 'MMM y', yMMMd: 'd. MMM y', yMMMEd: 'E, d. MMM y', yMMMM: 'MMMM y',
      Md: 'd.M.', MEd: 'E, d.M.', MMM: 'LLL', MMMd: 'd. MMM', MMMEd: 'E, d. MMM', MMMMd: 'd. MMMM',
      Ed: 'E, d.',
      h: 'h a', H: "HH 'Uhr'", m: 'm', s: 's', S: 'S', z: 'z',
      hm: 'h:mm a', Hm: 'H:mm', hms: 'h:mm:ss a', Hms: 'HH:mm:ss', ms: 'mm:ss',
      Ehm: 'E h:mm a', EHm: 'E, HH:mm', Ehms: 'E, h:mm:ss a', EHms: 'E, HH:mm:ss', Eh: "E, h 'Uhr' a"
    },
    fieldNames: { G: 'Epoche', y: 'Jahr', M: 'Monat', E: 'Wochentag', d: 'Tag', h: 'Stunde', H: 'Stunde', m: 'Minute', s: 'Sekunde', S: 'Sekundenbruchteil', z: 'Zeitzone' }
  },
  zones: {
    gmt: 'GMT{0}',
    gmtZero: 'GMT',
    utcShort: 'UTC',
    utcLong: 'Koordinierte Weltzeit',
    zeroShort: 'GMT+0',
    zeroLong: 'Mittlere Greenwich-Zeit',
    short: { 'central-european': ['MEZ', 'MESZ'], 'eastern-european': ['OEZ', 'OESZ'] },
    long: {
      'alaska': ['Alaska-Normalzeit', 'Alaska-Sommerzeit'],
      'australian-eastern': ['Ostaustralische Normalzeit', 'Ostaustralische Sommerzeit'],
      'australian-western': ['Westaustralische Normalzeit', 'Westaustralische Sommerzeit'],
      'brasilia': ['Brasília-Normalzeit', 'Brasília-Sommerzeit'],
      'central': ['Nordamerikanische Zentral-Normalzeit', 'Nordamerikanische Zentral-Sommerzeit'],
      'central-european': ['Mitteleuropäische Normalzeit', 'Mitteleuropäische Sommerzeit'],
      'china': ['Chinesische Normalzeit', 'Chinesische Sommerzeit'],
      'eastern': ['Nordamerikanische Ostküsten-Normalzeit', 'Nordamerikanische Ostküsten-Sommerzeit'],
      'eastern-european': ['Osteuropäische Normalzeit', 'Osteuropäische Sommerzeit'],
      'gulf': ['Golf-Zeit', 'Golf-Sommerzeit'],
      'hawaii': ['Hawaii-Aleuten-Normalzeit', 'Hawaii-Aleuten-Sommerzeit'],
      'hong-kong': ['Hongkong-Normalzeit', 'Hongkong-Sommerzeit'],
      'india': ['Indische Normalzeit', 'Indische Sommerzeit'],
      'indochina': ['Indochina-Zeit', 'Indochina-Zeit'],
      'japan': ['Japanische Normalzeit', 'Japanische Sommerzeit'],
      'korea': ['Koreanische Normalzeit', 'Koreanische Sommerzeit'],
      'london': ['Mittlere Greenwich-Zeit', 'Britische Sommerzeit'],
      'moscow': ['Moskauer Normalzeit', 'Moskauer Sommerzeit'],
      'mountain': ['Rocky-Mountain-Normalzeit', 'Rocky-Mountain-Sommerzeit'],
      'new-zealand': ['Neuseeland-Normalzeit', 'Neuseeland-Sommerzeit'],
      'pacific': ['Nordamerikanische Westküsten-Normalzeit', 'Nordamerikanische Westküsten-Sommerzeit'],
      'singapore': ['Singapurische Normalzeit', 'Singapurische Sommerzeit'],
      'south-africa': ['Südafrikanische Zeit', 'Südafrikanische Sommerzeit'],
      'taipei': ['Taipeh-Normalzeit', 'Taipeh-Sommerzeit']
    }
  },
  numbers: {
    decimal: ',',
    group: '.',
    minus: '-',
    plus: '+',
    percent: '%',
    exponent: 'E',
    nan: 'NaN',
    infinity: '\u221e',
    minimumGroupingDigits: 1,
    patterns: { decimal: '#,##0.###', percent: '#,##0\u00a0%', currency: '#,##0.00\u00a0\u00a4', accounting: '#,##0.00\u00a0\u00a4' },
    currencyName: '{0} {1}',
    compactShort: [[6, '0\u00a0Mio.'], [9, '0\u00a0Mrd.'], [12, '0\u00a0Bio.']],
    compactLong: [
      [3, { one: '0 Tausend', other: '0 Tausend' }], [6, { one: '0 Million', other: '0 Millionen' }],
      [9, { one: '0 Milliarde', other: '0 Milliarden' }], [12, { one: '0 Billion', other: '0 Billionen' }]
    ]
  },
  currencies: {
    symbols: {
      AUD: 'AU$', BRL: 'R$', CAD: 'CA$', CNY: 'CN¥', EUR: '€', GBP: '£', HKD: 'HK$', ILS: '₪', INR: '₹', JPY: '¥', KRW: '₩', MXN: 'MX$', NZD: 'NZ$',
      TWD: 'NT$', USD: '$', VND: '₫', XAF: 'FCFA', XCD: 'EC$', XOF: 'F\u202fCFA', XPF: 'CFPF'
    },
    narrow: { USD: '$', EUR: '€', GBP: '£', JPY: '¥', CNY: '¥', CAD: '$', AUD: '$', CHF: 'CHF', INR: '₹', KRW: '₩', MXN: '$', BRL: 'R$', HKD: '$', NZD: '$', SGD: '$', TWD: 'NT$', RUB: '₽', SEK: 'kr' },
    names: {
      AUD: ['Australischer Dollar', 'Australische Dollar'], BRL: ['Brasilianischer Real', 'Brasilianische Real'],
      CAD: ['Kanadischer Dollar', 'Kanadische Dollar'], CHF: ['Schweizer Franken', 'Schweizer Franken'], CNY: ['Renminbi Yuan', 'Renminbi Yuan'],
      EUR: ['Euro', 'Euro'], GBP: ['Britisches Pfund', 'Britische Pfund'], HKD: ['Hongkong-Dollar', 'Hongkong-Dollar'],
      INR: ['Indische Rupie', 'Indische Rupien'], JPY: ['Japanischer Yen', 'Japanische Yen'], KRW: ['Südkoreanischer Won', 'Südkoreanische Won'],
      MXN: ['Mexikanischer Peso', 'Mexikanische Pesos'], NZD: ['Neuseeland-Dollar', 'Neuseeland-Dollar'], RUB: ['Russischer Rubel', 'Russische Rubel'],
      SEK: ['Schwedische Krone', 'Schwedische Kronen'], SGD: ['Singapur-Dollar', 'Singapur-Dollar'], TWD: ['Neuer Taiwan-Dollar', 'Neue Taiwan-Dollar'],
      USD: ['US-Dollar', 'US-Dollar']
    }
  },
  plurals: {
    cardinalCategories: ['one', 'other'],
    ordinalCategories: ['other'],
    cardinal: function (o) { return o.i === 1 && o.v === 0 ? 'one' : 'other'; },
    ordinal: function () { return 'other'; },
    range: function (a, b) { return b === 'one' ? 'one' : 'other'; }
  },
  list: {
    conjunction: { long: ['{0} und {1}', '{0}, {1}', '{0} und {1}'], short: ['{0} und {1}', '{0}, {1}', '{0} und {1}'], narrow: ['{0} und {1}', '{0}, {1}', '{0} und {1}'] },
    disjunction: { long: ['{0} oder {1}', '{0}, {1}', '{0} oder {1}'], short: ['{0} oder {1}', '{0}, {1}', '{0} oder {1}'], narrow: ['{0} oder {1}', '{0}, {1}', '{0} oder {1}'] },
    unit: { long: ['{0}, {1}', '{0}, {1}', '{0} und {1}'], short: ['{0}, {1}', '{0}, {1}', '{0} und {1}'], narrow: ['{0}, {1}', '{0}, {1}', '{0} und {1}'] }
  },
  units: {
    per: ['{0} pro {1}', '{0}/{1}', '{0}/{1}'],
    perUnit: { 'second': ['{0} pro Sekunde', '{0}/s', '{0}/s'] },
    names: {
      'acre': [['{0} Acre', '{0} Acres'], '{0} ac', '{0} ac'],
      'bit': ['{0} Bit', '{0} Bit', '{0} b'],
      'byte': ['{0} Byte', '{0} Byte', '{0} B'],
      'celsius': ['{0} Grad Celsius', '{0} °C', '{0} °C'],
      'centimeter': ['{0} Zentimeter', '{0} cm', '{0} cm'],
      'day': [['{0} Tag', '{0} Tage'], ['{0} Tg.', '{0} Tg.'], '{0} T'],
      'degree': ['{0} Grad', '{0}°', '{0}°'],
      'fahrenheit': ['{0} Grad Fahrenheit', '{0} °F', '{0}°F'],
      'fluid-ounce': [['{0} Flüssigunze', '{0} Flüssigunzen'], '{0} fl. oz.', '{0} fl. oz.'],
      'foot': ['{0} Fuß', '{0} ft', '{0} ft'],
      'gallon': [['{0} Gallone', '{0} Gallonen'], '{0} gal', '{0} gal'],
      'gigabit': ['{0} Gigabit', '{0} Gb', '{0} Gb'],
      'gigabyte': ['{0} Gigabyte', '{0} GB', '{0} GB'],
      'gram': ['{0} Gramm', '{0} g', '{0} g'],
      'hectare': ['{0} Hektar', '{0} ha', '{0} ha'],
      'hour': [['{0} Stunde', '{0} Stunden'], ['{0} Std.', '{0} Std.'], '{0}h'],
      'inch': ['{0} Zoll', '{0} in', '{0} in'],
      'kilobit': ['{0} Kilobit', '{0} kb', '{0} kb'],
      'kilobyte': ['{0} Kilobyte', '{0} kB', '{0} kB'],
      'kilogram': ['{0} Kilogramm', '{0} kg', '{0} kg'],
      'kilometer': ['{0} Kilometer', '{0} km', '{0} km'],
      'kilometer-per-hour': ['{0} Kilometer pro Stunde', '{0} km/h', '{0} km/h'],
      'liter': ['{0} Liter', '{0} l', '{0} l'],
      'megabit': ['{0} Megabit', '{0} Mb', '{0} Mb'],
      'megabyte': ['{0} Megabyte', '{0} MB', '{0} MB'],
      'meter': ['{0} Meter', '{0} m', '{0} m'],
      'microsecond': [['{0} Mikrosekunde', '{0} Mikrosekunden'], '{0} μs', '{0} μs'],
      'mile': [['{0} Meile', '{0} Meilen'], '{0} mi', '{0} mi'],
      'mile-per-hour': [['{0} Meile pro Stunde', '{0} Meilen pro Stunde'], '{0} mi/h', '{0} mi/h'],
      'mile-scandinavian': [['{0} skandinavische Meile', '{0} skandinavische Meilen'], '{0} smi', '{0} smi'],
      'milliliter': ['{0} Milliliter', '{0} ml', '{0} ml'],
      'millimeter': ['{0} Millimeter', '{0} mm', '{0} mm'],
      'millisecond': [['{0} Millisekunde', '{0} Millisekunden'], '{0} ms', '{0} ms'],
      'minute': [['{0} Minute', '{0} Minuten'], '{0} Min.', '{0} Min.'],
      'month': [['{0} Monat', '{0} Monate'], ['{0} Mon.', '{0} Mon.'], '{0} M'],
      'nanosecond': [['{0} Nanosekunde', '{0} Nanosekunden'], '{0} ns', '{0} ns'],
      'ounce': [['{0} Unze', '{0} Unzen'], '{0} oz', '{0} oz'],
      'percent': ['{0} Prozent', '{0}\u00a0%', '{0}\u00a0%'],
      'petabyte': ['{0} Petabyte', '{0} PB', '{0} PB'],
      'pound': ['{0} Pfund', '{0} lb', '{0} lb'],
      'second': [['{0} Sekunde', '{0} Sekunden'], '{0} Sek.', '{0} Sek.'],
      'stone': [['{0} Stone', '{0} Stones'], '{0} st', '{0} st'],
      'terabit': ['{0} Terabit', '{0} Tb', '{0} Tb'],
      'terabyte': ['{0} Terabyte', '{0} TB', '{0} TB'],
      'week': [['{0} Woche', '{0} Wochen'], ['{0} Wo.', '{0} Wo.'], '{0} W'],
      'yard': [['{0} Yard', '{0} Yards'], '{0} yd', '{0} yd'],
      'year': [['{0} Jahr', '{0} Jahre'], ['{0} J', '{0} J'], '{0} J']
    }
  },
  relative: {
    second: {
      long: ['in {0} Sekunde', 'in {0} Sekunden', 'vor {0} Sekunde', 'vor {0} Sekunden', { 0: 'jetzt' }],
      short: ['in {0} Sek.', 'in {0} Sek.', 'vor {0} Sek.', 'vor {0} Sek.', { 0: 'jetzt' }],
      narrow: ['in {0} s', 'in {0} s', 'vor {0} s', 'vor {0} s', { 0: 'jetzt' }]
    },
    minute: {
      long: ['in {0} Minute', 'in {0} Minuten', 'vor {0} Minute', 'vor {0} Minuten', { 0: 'in dieser Minute' }],
      short: ['in {0} Min.', 'in {0} Min.', 'vor {0} Min.', 'vor {0} Min.', { 0: 'in dieser Minute' }],
      narrow: ['in {0} m', 'in {0} m', 'vor {0} m', 'vor {0} m', { 0: 'in dieser Minute' }]
    },
    hour: {
      long: ['in {0} Stunde', 'in {0} Stunden', 'vor {0} Stunde', 'vor {0} Stunden', { 0: 'in dieser Stunde' }],
      short: ['in {0} Std.', 'in {0} Std.', 'vor {0} Std.', 'vor {0} Std.', { 0: 'in dieser Stunde' }],
      narrow: ['in {0} Std.', 'in {0} Std.', 'vor {0} Std.', 'vor {0} Std.', { 0: 'in dieser Stunde' }]
    },
    day: {
      long: ['in {0} Tag', 'in {0} Tagen', 'vor {0} Tag', 'vor {0} Tagen', { '-2': 'vorgestern', '-1': 'gestern', 0: 'heute', 1: 'morgen', 2: 'übermorgen' }],
      short: ['in {0} Tag', 'in {0} Tagen', 'vor {0} Tag', 'vor {0} Tagen', { '-2': 'vorgestern', '-1': 'gestern', 0: 'heute', 1: 'morgen', 2: 'übermorgen' }],
      narrow: ['in {0} Tag', 'in {0} Tagen', 'vor {0} Tag', 'vor {0} Tagen', { '-2': 'vorgestern', '-1': 'gestern', 0: 'heute', 1: 'morgen', 2: 'übermorgen' }]
    },
    week: {
      long: ['in {0} Woche', 'in {0} Wochen', 'vor {0} Woche', 'vor {0} Wochen', { '-1': 'letzte Woche', 0: 'diese Woche', 1: 'nächste Woche' }],
      short: ['in {0} Woche', 'in {0} Wochen', 'vor {0} Woche', 'vor {0} Wochen', { '-1': 'letzte Woche', 0: 'diese Woche', 1: 'nächste Woche' }],
      narrow: ['in {0} Wo.', 'in {0} Wo.', 'vor {0} Wo.', 'vor {0} Wo.', { '-1': 'letzte Woche', 0: 'diese Woche', 1: 'nächste Woche' }]
    },
    month: {
      long: ['in {0} Monat', 'in {0} Monaten', 'vor {0} Monat', 'vor {0} Monaten', { '-1': 'letzten Monat', 0: 'diesen Monat', 1: 'nächsten Monat' }],
      short: ['in {0} Monat', 'in {0} Monaten', 'vor {0} Monat', 'vor {0}\u00a0Monaten', { '-1': 'letzten Monat', 0: 'diesen Monat', 1: 'nächsten Monat' }],
      narrow: ['in {0} Monat', 'in {0} Monaten', 'vor {0}\u00a0Monat', 'vor {0} Monaten', { '-1': 'letzten Monat', 0: 'diesen Monat', 1: 'nächsten Monat' }]
    },
    quarter: {
      long: ['in {0} Quartal', 'in {0} Quartalen', 'vor {0} Quartal', 'vor {0} Quartalen', { '-1': 'letztes Quartal', 0: 'dieses Quartal', 1: 'nächstes Quartal' }],
      short: ['in {0} Quart.', 'in {0} Quart.', 'vor {0} Quart.', 'vor {0} Quart.', { '-1': 'letztes Quartal', 0: 'dieses Quartal', 1: 'nächstes Quartal' }],
      narrow: ['in {0} Q', 'in {0} Q', 'vor {0} Q', 'vor {0} Q', { '-1': 'letztes Quartal', 0: 'dieses Quartal', 1: 'nächstes Quartal' }]
    },
    year: {
      long: ['in {0} Jahr', 'in {0} Jahren', 'vor {0} Jahr', 'vor {0} Jahren', { '-1': 'letztes Jahr', 0: 'dieses Jahr', 1: 'nächstes Jahr' }],
      short: ['in {0} Jahr', 'in {0} Jahren', 'vor {0} Jahr', 'vor {0} Jahren', { '-1': 'letztes Jahr', 0: 'dieses Jahr', 1: 'nächstes Jahr' }],
      narrow: ['in {0} Jahr', 'in {0} Jahren', 'vor {0} Jahr', 'vor {0} Jahren', { '-1': 'letztes Jahr', 0: 'dieses Jahr', 1: 'nächstes Jahr' }]
    }
  }
})
