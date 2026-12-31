// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The locale data of Spanish, which bind/prelude/intl.js reads (see en.js for the form).
({
  regions: 'AR BO BR BZ CL CO CR CU DO EA EC ES GQ GT HN IC MX NI PA PE PH PR PY SV US UY VE',
  hourCycle: 'h23',
  hourCycle12: 'h12',
  hourCycle24: 'h23',
  dates: {
    months: {
      long: ['enero', 'febrero', 'marzo', 'abril', 'mayo', 'junio', 'julio', 'agosto', 'septiembre', 'octubre', 'noviembre', 'diciembre'],
      short: ['ene', 'feb', 'mar', 'abr', 'may', 'jun', 'jul', 'ago', 'sept', 'oct', 'nov', 'dic'],
      narrow: ['E', 'F', 'M', 'A', 'M', 'J', 'J', 'A', 'S', 'O', 'N', 'D']
    },
    weekdays: {
      long: ['domingo', 'lunes', 'martes', 'miércoles', 'jueves', 'viernes', 'sábado'],
      short: ['dom', 'lun', 'mar', 'mié', 'jue', 'vie', 'sáb'],
      narrow: ['D', 'L', 'M', 'X', 'J', 'V', 'S']
    },
    dayPeriods: { am: 'a. m.', pm: 'p. m.' },
    eras: { long: ['antes de Cristo', 'después de Cristo'], short: ['a. C.', 'd. C.'], narrow: ['a. C.', 'd. C.'] },
    dateStyles: { full: "EEEE, d 'de' MMMM 'de' y", long: "d 'de' MMMM 'de' y", medium: 'd MMM y', short: 'd/M/yy' },
    timeStyles: { full: 'H:mm:ss (zzzz)', long: 'H:mm:ss z', medium: 'H:mm:ss', short: 'H:mm' },
    dateTime: { full: '{1}, {0}', long: "{1} 'a las' {0}", medium: '{1}, {0}', short: '{1}, {0}' },
    skeletons: {
      G: 'G', y: 'y', M: 'L', E: 'ccc', d: 'd',
      Gy: 'y G', GyMd: 'd/M/y G', GyMMM: 'MMM y G', GyMMMd: "d MMM y G", GyMMMEd: 'E, d MMM y G',
      yM: 'M/y', yMd: 'd/M/y', yMEd: 'EEE, d/M/y', yMMM: 'MMM y', yMMMd: 'd MMM y', yMMMEd: 'EEE, d MMM y', yMMMM: "MMMM 'de' y",
      Md: 'd/M', MEd: 'E, d/M', MMM: 'LLL', MMMd: 'd MMM', MMMEd: 'E, d MMM', MMMMd: "d 'de' MMMM",
      Ed: 'E d',
      h: 'h a', H: 'H', m: 'm', s: 's', S: 'S', z: 'z',
      hm: 'h:mm a', Hm: 'H:mm', hms: 'h:mm:ss a', Hms: 'H:mm:ss', ms: 'mm:ss',
      Ehm: 'E, h:mm a', EHm: 'E, H:mm', Ehms: 'E, h:mm:ss a', EHms: 'E, H:mm:ss', Eh: 'E, h a'
    },
    fieldNames: { G: 'era', y: 'año', M: 'mes', E: 'día de la semana', d: 'día', h: 'hora', H: 'hora', m: 'minuto', s: 'segundo', S: 'fracción de segundo', z: 'zona horaria' }
  },
  zones: {
    gmt: 'GMT{0}',
    gmtZero: 'GMT',
    utcShort: 'UTC',
    utcLong: 'tiempo universal coordinado',
    zeroShort: 'GMT',
    zeroLong: 'hora del meridiano de Greenwich',
    short: { 'central-european': ['CET', 'CEST'], 'eastern-european': ['EET', 'EEST'] },
    long: {
      'alaska': ['hora estándar de Alaska', 'hora de verano de Alaska'],
      'australian-eastern': ['hora estándar de Australia oriental', 'hora de verano de Australia oriental'],
      'australian-western': ['hora estándar de Australia occidental', 'hora de verano de Australia occidental'],
      'brasilia': ['hora estándar de Brasilia', 'hora de verano de Brasilia'],
      'central': ['hora estándar central', 'hora de verano central'],
      'central-european': ['hora estándar de Europa central', 'hora de verano de Europa central'],
      'china': ['hora estándar de China', 'hora de verano de China'],
      'eastern': ['hora estándar oriental', 'hora de verano oriental'],
      'eastern-european': ['hora estándar de Europa oriental', 'hora de verano de Europa oriental'],
      'gulf': ['hora estándar del Golfo', 'hora de verano del Golfo'],
      'hawaii': ['hora estándar de Hawái-Aleutianas', 'hora de verano de Hawái-Aleutianas'],
      'hong-kong': ['hora estándar de Hong Kong', 'hora de verano de Hong Kong'],
      'india': ['hora estándar de la India', 'hora de verano de la India'],
      'indochina': ['hora de Indochina', 'hora de Indochina'],
      'japan': ['hora estándar de Japón', 'hora de verano de Japón'],
      'korea': ['hora estándar de Corea', 'hora de verano de Corea'],
      'london': ['hora del meridiano de Greenwich', 'hora de verano británica'],
      'moscow': ['hora estándar de Moscú', 'hora de verano de Moscú'],
      'mountain': ['hora estándar de las Montañas Rocosas', 'hora de verano de las Montañas Rocosas'],
      'new-zealand': ['hora estándar de Nueva Zelanda', 'hora de verano de Nueva Zelanda'],
      'pacific': ['hora estándar del Pacífico', 'hora de verano del Pacífico'],
      'singapore': ['hora estándar de Singapur', 'hora de verano de Singapur'],
      'south-africa': ['hora de Sudáfrica', 'hora de verano de Sudáfrica'],
      'taipei': ['hora estándar de Taipéi', 'hora de verano de Taipéi']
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
    minimumGroupingDigits: 2,
    patterns: { decimal: '#,##0.###', percent: '#,##0\u00a0%', currency: '#,##0.00\u00a0\u00a4', accounting: '#,##0.00\u00a0\u00a4' },
    currencyName: '{0} {1}',
    compactShort: [[3, '0\u00a0mil'], [6, '0\u00a0M'], [12, '0\u00a0B']],
    compactLong: [
      [3, { one: '0 mil', other: '0 mil' }], [6, { one: '0 millón', other: '0 millones' }], [9, { one: '0 mil millones', other: '0 mil millones' }],
      [12, { one: '0 billón', other: '0 billones' }]
    ]
  },
  currencies: {
    symbols: {
      AUD: 'AUD', BRL: 'BRL', CAD: 'CAD', CNY: 'CNY', EUR: '€', GBP: 'GBP', HKD: 'HKD', ILS: 'ILS', INR: 'INR', JPY: 'JPY', KRW: 'KRW', MXN: 'MXN',
      NZD: 'NZD', TWD: 'TWD', USD: 'US$', VND: 'VND', XAF: 'FCFA', XCD: 'XCD', XOF: 'F\u202fCFA', XPF: 'CFPF'
    },
    narrow: { USD: '$', EUR: '€', GBP: '£', JPY: '¥', CNY: '¥', CAD: '$', AUD: '$', CHF: 'CHF', INR: '₹', KRW: '₩', MXN: '$', BRL: 'R$', HKD: '$', NZD: '$', SGD: '$', TWD: 'NT$', RUB: '₽', SEK: 'kr' },
    names: {
      AUD: ['dólar australiano', 'dólares australianos'], BRL: ['real brasileño', 'reales brasileños'], CAD: ['dólar canadiense', 'dólares canadienses'],
      CHF: ['franco suizo', 'francos suizos'], CNY: ['yuan renminbi', 'yuanes renminbi'], EUR: ['euro', 'euros'], GBP: ['libra esterlina', 'libras esterlinas'],
      HKD: ['dólar hongkonés', 'dólares hongkoneses'], INR: ['rupia india', 'rupias indias'], JPY: ['yen japonés', 'yenes japoneses'],
      KRW: ['won surcoreano', 'wons surcoreanos'], MXN: ['peso mexicano', 'pesos mexicanos'], NZD: ['dólar neozelandés', 'dólares neozelandeses'],
      RUB: ['rublo ruso', 'rublos rusos'], SEK: ['corona sueca', 'coronas suecas'], SGD: ['dólar singapurense', 'dólares singapurenses'],
      TWD: ['nuevo dólar taiwanés', 'nuevos dólares taiwaneses'], USD: ['dólar estadounidense', 'dólares estadounidenses']
    }
  },
  plurals: {
    cardinalCategories: ['one', 'many', 'other'],
    ordinalCategories: ['other'],
    cardinal: function (o) {
      if (o.n === 1) return 'one';
      if (o.e === 0 && o.i !== 0 && o.v === 0 && o.i % 1000000 === 0 || o.e !== 0 && (o.e < 0 || o.e > 5)) return 'many';
      return 'other';
    },
    ordinal: function () { return 'other'; }
  },
  list: {
    conjunction: { long: ['{0} y {1}', '{0}, {1}', '{0} y {1}'], short: ['{0} y {1}', '{0}, {1}', '{0} y {1}'], narrow: ['{0} y {1}', '{0}, {1}', '{0} y {1}'] },
    disjunction: { long: ['{0} o {1}', '{0}, {1}', '{0} o {1}'], short: ['{0} o {1}', '{0}, {1}', '{0} o {1}'], narrow: ['{0} o {1}', '{0}, {1}', '{0} o {1}'] },
    unit: { long: ['{0} y {1}', '{0}, {1}', '{0} y {1}'], short: ['{0} y {1}', '{0}, {1}', '{0}, {1}'], narrow: ['{0} {1}', '{0} {1}', '{0} {1}'] },
    // "y" is "e" before a word that begins with the sound i, and "o" is "u" before the sound o.
    adjust: function (type, pattern, next) {
      var word = String(next).toLowerCase();
      if (type === 'conjunction' && /^(i|hi(?![ae]))/.test(word)) return pattern.replace(' y ', ' e ');
      if (type === 'disjunction' && /^(o|ho|8|11($|[^0-9]))/.test(word)) return pattern.replace(' o ', ' u ');
      return pattern;
    }
  },
  units: {
    per: ['{0} por {1}', '{0}/{1}', '{0}/{1}'],
    perUnit: { 'second': ['{0} por segundo', '{0}/s', '{0}/s'] },
    names: {
      'acre': [['{0} acre', '{0} acres'], '{0} ac', '{0}ac'],
      'bit': [['{0} bit', '{0} bits'], '{0} b', '{0}b'],
      'byte': [['{0} byte', '{0} bytes'], '{0} B', '{0}B'],
      'celsius': [['{0} grado Celsius', '{0} grados Celsius'], '{0} °C', '{0}°C'],
      'centimeter': [['{0} centímetro', '{0} centímetros'], '{0} cm', '{0}cm'],
      'day': [['{0} día', '{0} días'], ['{0} d', '{0} d'], '{0}d'],
      'degree': [['{0} grado', '{0} grados'], '{0}°', '{0}°'],
      'fahrenheit': [['{0} grado Fahrenheit', '{0} grados Fahrenheit'], '{0} °F', '{0}°F'],
      'fluid-ounce': [['{0} onza líquida', '{0} onzas líquidas'], '{0} fl oz', '{0}fl oz'],
      'foot': [['{0} pie', '{0} pies'], '{0} ft', '{0}ft'],
      'gallon': [['{0} galón', '{0} galones'], '{0} gal', '{0}gal'],
      'gigabit': [['{0} gigabit', '{0} gigabits'], '{0} Gb', '{0}Gb'],
      'gigabyte': [['{0} gigabyte', '{0} gigabytes'], '{0} GB', '{0}GB'],
      'gram': [['{0} gramo', '{0} gramos'], '{0} g', '{0}g'],
      'hectare': [['{0} hectárea', '{0} hectáreas'], '{0} ha', '{0}ha'],
      'hour': [['{0} hora', '{0} horas'], '{0} h', '{0}h'],
      'inch': [['{0} pulgada', '{0} pulgadas'], '{0} in', '{0}in'],
      'kilobit': [['{0} kilobit', '{0} kilobits'], '{0} kb', '{0}kb'],
      'kilobyte': [['{0} kilobyte', '{0} kilobytes'], '{0} kB', '{0}kB'],
      'kilogram': [['{0} kilogramo', '{0} kilogramos'], '{0} kg', '{0}kg'],
      'kilometer': [['{0} kilómetro', '{0} kilómetros'], '{0} km', '{0}km'],
      'kilometer-per-hour': [['{0} kilómetro por hora', '{0} kilómetros por hora'], '{0} km/h', '{0}km/h'],
      'liter': [['{0} litro', '{0} litros'], '{0} l', '{0}l'],
      'megabit': [['{0} megabit', '{0} megabits'], '{0} Mb', '{0}Mb'],
      'megabyte': [['{0} megabyte', '{0} megabytes'], '{0} MB', '{0}MB'],
      'meter': [['{0} metro', '{0} metros'], '{0} m', '{0}m'],
      'microsecond': [['{0} microsegundo', '{0} microsegundos'], '{0} μs', '{0}μs'],
      'mile': [['{0} milla', '{0} millas'], '{0} mi', '{0}mi'],
      'mile-per-hour': [['{0} milla por hora', '{0} millas por hora'], '{0} mi/h', '{0}mi/h'],
      'mile-scandinavian': [['{0} milla escandinava', '{0} millas escandinavas'], '{0} mi esc.', '{0}mi esc'],
      'milliliter': [['{0} mililitro', '{0} mililitros'], '{0} ml', '{0} ml'],
      'millimeter': [['{0} milímetro', '{0} milímetros'], '{0} mm', '{0}mm'],
      'millisecond': [['{0} milisegundo', '{0} milisegundos'], '{0} ms', '{0}ms'],
      'minute': [['{0} minuto', '{0} minutos'], '{0} min', '{0}min'],
      'month': [['{0} mes', '{0} meses'], '{0} m.', '{0}m'],
      'nanosecond': [['{0} nanosegundo', '{0} nanosegundos'], '{0} ns', '{0}ns'],
      'ounce': [['{0} onza', '{0} onzas'], '{0} oz', '{0}oz'],
      'percent': ['{0} por ciento', '{0}\u00a0%', '{0}\u00a0%'],
      'petabyte': [['{0} petabyte', '{0} petabytes'], '{0} PB', '{0}PB'],
      'pound': [['{0} libra', '{0} libras'], '{0} lb', '{0}lb'],
      'second': [['{0} segundo', '{0} segundos'], '{0} s', '{0}s'],
      'stone': [['{0} stone', '{0} stones'], '{0} st', '{0}st'],
      'terabit': [['{0} terabit', '{0} terabits'], '{0} Tb', '{0}Tb'],
      'terabyte': [['{0} terabyte', '{0} terabytes'], '{0} TB', '{0}TB'],
      'week': [['{0} semana', '{0} semanas'], '{0} sem.', '{0}sem'],
      'yard': [['{0} yarda', '{0} yardas'], '{0} yd', '{0}yd'],
      'year': [['{0} año', '{0} años'], ['{0} a', '{0} a'], '{0}a']
    }
  },
  relative: {
    second: {
      long: ['dentro de {0} segundo', 'dentro de {0} segundos', 'hace {0} segundo', 'hace {0} segundos', { 0: 'ahora' }],
      short: ['dentro de {0} s', 'dentro de {0} s', 'hace {0} s', 'hace {0} s', { 0: 'ahora' }],
      narrow: ['dentro de {0} s', 'dentro de {0} s', 'hace {0} s', 'hace {0} s', { 0: 'ahora' }]
    },
    minute: {
      long: ['dentro de {0} minuto', 'dentro de {0} minutos', 'hace {0} minuto', 'hace {0} minutos', { 0: 'este minuto' }],
      short: ['dentro de {0} min', 'dentro de {0} min', 'hace {0} min', 'hace {0} min', { 0: 'este minuto' }],
      narrow: ['dentro de {0} min', 'dentro de {0} min', 'hace {0} min', 'hace {0} min', { 0: 'este minuto' }]
    },
    hour: {
      long: ['dentro de {0} hora', 'dentro de {0} horas', 'hace {0} hora', 'hace {0} horas', { 0: 'esta hora' }],
      short: ['dentro de {0} h', 'dentro de {0} h', 'hace {0} h', 'hace {0} h', { 0: 'esta hora' }],
      narrow: ['dentro de {0} h', 'dentro de {0} h', 'hace {0} h', 'hace {0} h', { 0: 'esta hora' }]
    },
    day: {
      long: ['dentro de {0} día', 'dentro de {0} días', 'hace {0} día', 'hace {0} días', { '-2': 'anteayer', '-1': 'ayer', 0: 'hoy', 1: 'mañana', 2: 'pasado mañana' }],
      short: ['dentro de {0} d', 'dentro de {0} d', 'hace {0} d', 'hace {0} d', { '-2': 'anteayer', '-1': 'ayer', 0: 'hoy', 1: 'mañana', 2: 'pasado mañana' }],
      narrow: ['dentro de {0} d', 'dentro de {0} d', 'hace {0} d', 'hace {0} d', { '-2': 'anteayer', '-1': 'ayer', 0: 'hoy', 1: 'mañana', 2: 'pasado mañana' }]
    },
    week: {
      long: ['dentro de {0} semana', 'dentro de {0} semanas', 'hace {0} semana', 'hace {0} semanas', { '-1': 'la semana pasada', 0: 'esta semana', 1: 'la próxima semana' }],
      short: ['dentro de {0} sem.', 'dentro de {0} sem.', 'hace {0} sem.', 'hace {0} sem.', { '-1': 'sem. ant.', 0: 'esta sem.', 1: 'próx. sem.' }],
      narrow: ['dentro de {0} sem.', 'dentro de {0} sem.', 'hace {0} sem.', 'hace {0} sem.', { '-1': 'sem. ant.', 0: 'esta sem.', 1: 'próx. sem.' }]
    },
    month: {
      long: ['dentro de {0} mes', 'dentro de {0} meses', 'hace {0} mes', 'hace {0} meses', { '-1': 'el mes pasado', 0: 'este mes', 1: 'el próximo mes' }],
      short: ['dentro de {0} m', 'dentro de {0} m', 'hace {0} m', 'hace {0} m', { '-1': 'el mes pasado', 0: 'este mes', 1: 'el próximo mes' }],
      narrow: ['dentro de {0} m', 'dentro de {0} m', 'hace {0} m', 'hace {0} m', { '-1': 'el mes pasado', 0: 'este mes', 1: 'el próximo mes' }]
    },
    quarter: {
      long: ['dentro de {0} trimestre', 'dentro de {0} trimestres', 'hace {0} trimestre', 'hace {0} trimestres', { '-1': 'el trimestre pasado', 0: 'este trimestre', 1: 'el próximo trimestre' }],
      short: ['dentro de {0} trim.', 'dentro de {0} trim.', 'hace {0} trim.', 'hace {0} trim.', { '-1': 'el trimestre pasado', 0: 'este trimestre', 1: 'el próximo trimestre' }],
      narrow: ['dentro de {0} trim.', 'dentro de {0} trim.', 'hace {0} trim.', 'hace {0} trim.', { '-1': 'el trimestre pasado', 0: 'este trimestre', 1: 'el próximo trimestre' }]
    },
    year: {
      long: ['dentro de {0} año', 'dentro de {0} años', 'hace {0} año', 'hace {0} años', { '-1': 'el año pasado', 0: 'este año', 1: 'el próximo año' }],
      short: ['dentro de {0} a', 'dentro de {0} a', 'hace {0} a', 'hace {0} a', { '-1': 'el año pasado', 0: 'este año', 1: 'el próximo año' }],
      narrow: ['dentro de {0} a', 'dentro de {0} a', 'hace {0} a', 'hace {0} a', { '-1': 'el año pasado', 0: 'este año', 1: 'el próximo año' }]
    }
  }
})
