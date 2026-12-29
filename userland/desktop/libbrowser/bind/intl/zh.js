// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The locale data of Chinese (the simplified script), which bind/prelude/intl.js reads (see en.js for the form).
({
  regions: 'CN HK MO SG TW',
  hourCycle: 'h23',
  hourCycle12: 'h12',
  hourCycle24: 'h23',
  dates: {
    months: {
      long: ['一月', '二月', '三月', '四月', '五月', '六月', '七月', '八月', '九月', '十月', '十一月', '十二月'],
      short: ['1月', '2月', '3月', '4月', '5月', '6月', '7月', '8月', '9月', '10月', '11月', '12月'],
      narrow: ['1', '2', '3', '4', '5', '6', '7', '8', '9', '10', '11', '12']
    },
    weekdays: {
      long: ['星期日', '星期一', '星期二', '星期三', '星期四', '星期五', '星期六'],
      short: ['周日', '周一', '周二', '周三', '周四', '周五', '周六'],
      narrow: ['日', '一', '二', '三', '四', '五', '六']
    },
    dayPeriods: { am: '上午', pm: '下午' },
    eras: { long: ['公元前', '公元'], short: ['公元前', '公元'], narrow: ['公元前', '公元'] },
    dateStyles: { full: 'y年M月d日EEEE', long: 'y年M月d日', medium: 'y年M月d日', short: 'y/M/d' },
    timeStyles: { full: 'zzzz HH:mm:ss', long: 'z HH:mm:ss', medium: 'HH:mm:ss', short: 'HH:mm' },
    dateTime: { full: '{1} {0}', long: '{1} {0}', medium: '{1} {0}', short: '{1} {0}' },
    skeletons: {
      G: 'G', y: 'y年', M: 'M月', E: 'ccc', d: 'd日',
      Gy: 'Gy年', GyMd: 'Gy/M/d', GyMMM: 'Gy年M月', GyMMMd: 'Gy年M月d日', GyMMMEd: 'Gy年M月d日E',
      yM: 'y年M月', yMd: 'y/M/d', yMEd: 'y/M/dE', yMMM: 'y年M月', yMMMd: 'y年M月d日', yMMMEd: 'y年M月d日E', yMMMM: 'y年M月',
      yMEEEEd: 'y/M/dEEEE', yMMMEEEEd: 'y年M月d日EEEE',
      Md: 'M/d', MEd: 'M/dE', MMM: 'LLL', MMMd: 'M月d日', MMMEd: 'M月d日E', MMMMd: 'M月d日',
      MEEEEd: 'M/dEEEE', MMMEEEEd: 'M月d日EEEE',
      Ed: 'd日E', EEEEd: 'd日EEEE',
      h: 'ah时', H: 'H时', m: 'm', s: 's', S: 'S', z: 'z',
      hm: 'ah:mm', Hm: 'H:mm', hms: 'ah:mm:ss', Hms: 'HH:mm:ss', ms: 'mm:ss',
      hmv: 'v ah:mm', Hmv: 'v HH:mm', hmsv: 'v ah:mm:ss', Hmsv: 'v HH:mm:ss', hv: 'v ah时', Hv: 'v H时',
      Ehm: 'Eah:mm', EHm: 'EHH:mm', Ehms: 'Eah:mm:ss', EHms: 'EHH:mm:ss', Eh: 'Eah时'
    },
    fieldNames: { G: '时代', y: '年', M: '月', E: '星期', d: '日', h: '小时', H: '小时', m: '分钟', s: '秒', S: '毫秒', z: '时区' }
  },
  zones: {
    gmt: 'GMT{0}',
    gmtZero: 'GMT',
    utcShort: 'UTC',
    utcLong: '协调世界时',
    zeroShort: 'GMT+0',
    zeroLong: '格林尼治标准时间',
    short: {},
    long: {
      'alaska': ['阿拉斯加标准时间', '阿拉斯加夏令时间'],
      'australian-eastern': ['澳大利亚东部标准时间', '澳大利亚东部夏令时间'],
      'australian-western': ['澳大利亚西部标准时间', '澳大利亚西部夏令时间'],
      'brasilia': ['巴西利亚标准时间', '巴西利亚夏令时间'],
      'central': ['北美中部标准时间', '北美中部夏令时间'],
      'central-european': ['中欧标准时间', '中欧夏令时间'],
      'china': ['中国标准时间', '中国夏令时间'],
      'eastern': ['北美东部标准时间', '北美东部夏令时间'],
      'eastern-european': ['东欧标准时间', '东欧夏令时间'],
      'gulf': ['海湾标准时间', '海湾夏令时间'],
      'hawaii': ['夏威夷-阿留申标准时间', '夏威夷-阿留申夏令时间'],
      'hong-kong': ['香港标准时间', '香港夏令时间'],
      'india': ['印度时间', '印度夏令时间'],
      'indochina': ['中南半岛时间', '中南半岛时间'],
      'japan': ['日本标准时间', '日本夏令时间'],
      'korea': ['韩国标准时间', '韩国夏令时间'],
      'london': ['格林尼治标准时间', '英国夏令时间'],
      'moscow': ['莫斯科标准时间', '莫斯科夏令时间'],
      'mountain': ['北美山区标准时间', '北美山区夏令时间'],
      'new-zealand': ['新西兰标准时间', '新西兰夏令时间'],
      'pacific': ['北美太平洋标准时间', '北美太平洋夏令时间'],
      'singapore': ['新加坡标准时间', '新加坡夏令时间'],
      'south-africa': ['南非标准时间', '南非夏令时间'],
      'taipei': ['台北标准时间', '台北夏令时间']
    }
  },
  numbers: {
    decimal: '.',
    group: ',',
    minus: '-',
    plus: '+',
    percent: '%',
    exponent: 'E',
    nan: 'NaN',
    infinity: '\u221e',
    minimumGroupingDigits: 1,
    patterns: { decimal: '#,##0.###', percent: '#,##0%', currency: '\u00a4#,##0.00', accounting: '\u00a4#,##0.00;(\u00a4#,##0.00)' },
    currencyName: '{0}{1}',
    compactShort: [[4, '0万'], [8, '0亿'], [12, '0万亿']],
    compactLong: [[4, { other: '0万' }], [8, { other: '0亿' }], [12, { other: '0万亿' }]]
  },
  currencies: {
    symbols: {
      AUD: 'AU$', BRL: 'R$', CAD: 'CA$', CNY: '¥', EUR: '€', GBP: '£', HKD: 'HK$', ILS: '₪', INR: '₹', JPY: 'JP¥', KRW: '₩', MXN: 'MX$', NZD: 'NZ$',
      TWD: 'NT$', USD: 'US$', VND: '₫', XAF: 'FCFA', XCD: 'EC$', XOF: 'F\u202fCFA', XPF: 'CFPF'
    },
    narrow: { USD: '$', EUR: '€', GBP: '£', JPY: '¥', CNY: '¥', CAD: '$', AUD: '$', CHF: 'CHF', INR: '₹', KRW: '₩', MXN: '$', BRL: 'R$', HKD: '$', NZD: '$', SGD: '$', TWD: 'NT$', RUB: '₽', SEK: 'kr' },
    names: {
      AUD: '澳大利亚元', BRL: '巴西雷亚尔', CAD: '加拿大元', CHF: '瑞士法郎', CNY: '人民币', EUR: '欧元', GBP: '英镑', HKD: '港元', INR: '印度卢比',
      JPY: '日元', KRW: '韩元', MXN: '墨西哥比索', NZD: '新西兰元', RUB: '俄罗斯卢布', SEK: '瑞典克朗', SGD: '新加坡元', TWD: '新台币', USD: '美元'
    }
  },
  plurals: {
    cardinalCategories: ['other'],
    ordinalCategories: ['other'],
    cardinal: function () { return 'other'; },
    ordinal: function () { return 'other'; }
  },
  list: {
    conjunction: { long: ['{0}和{1}', '{0}、{1}', '{0}和{1}'], short: ['{0}和{1}', '{0}、{1}', '{0}和{1}'], narrow: ['{0}、{1}', '{0}、{1}', '{0}、{1}'] },
    disjunction: { long: ['{0}或{1}', '{0}、{1}', '{0}或{1}'], short: ['{0}或{1}', '{0}、{1}', '{0}或{1}'], narrow: ['{0}或{1}', '{0}、{1}', '{0}或{1}'] },
    unit: { long: ['{0}{1}', '{0}{1}', '{0}{1}'], short: ['{0}{1}', '{0}{1}', '{0}{1}'], narrow: ['{0}{1}', '{0}{1}', '{0}{1}'] }
  },
  units: {
    per: ['每{1}{0}', '{0}/{1}', '{0}/{1}'],
    perUnit: { 'second': ['每秒{0}', '{0}/秒', '{0}/s'] },
    names: {
      'acre': ['{0}英亩', '{0}英亩', '{0}ac'],
      'bit': ['{0}比特', '{0} b', '{0} b'],
      'byte': ['{0}字节', '{0} B', '{0} B'],
      'celsius': ['{0}摄氏度', '{0}°C', '{0}°C'],
      'centimeter': ['{0}厘米', '{0}厘米', '{0}厘米'],
      'day': ['{0}天', '{0}天', '{0}天'],
      'degree': ['{0}度', '{0}°', '{0}°'],
      'fahrenheit': ['{0}华氏度', '{0}°F', '{0}°F'],
      'fluid-ounce': ['{0}液盎司', '{0}液盎司', '{0}fl oz'],
      'foot': ['{0}英尺', '{0}英尺', '{0}′'],
      'gallon': ['{0}加仑', '{0}加仑', '{0}gal'],
      'gigabit': ['{0}吉比特', '{0} Gb', '{0} Gb'],
      'gigabyte': ['{0}吉字节', '{0} GB', '{0} GB'],
      'gram': ['{0}克', '{0} g', '{0}g'],
      'hectare': ['{0}公顷', '{0}公顷', '{0}ha'],
      'hour': ['{0}小时', '{0}小时', '{0}小时'],
      'inch': ['{0}英寸', '{0}英寸', '{0}″'],
      'kilobit': ['{0}千比特', '{0} kb', '{0} kb'],
      'kilobyte': ['{0}千字节', '{0} kB', '{0} kB'],
      'kilogram': ['{0}千克', '{0} kg', '{0}kg'],
      'kilometer': ['{0}公里', '{0}公里', '{0}公里'],
      'kilometer-per-hour': ['每小时{0}公里', '{0} km/h', '{0}km/h'],
      'liter': ['{0}升', '{0}升', '{0}升'],
      'megabit': ['{0}兆比特', '{0} Mb', '{0} Mb'],
      'megabyte': ['{0}兆字节', '{0} MB', '{0} MB'],
      'meter': ['{0}米', '{0}米', '{0}米'],
      'microsecond': ['{0}微秒', '{0}微秒', '{0}μs'],
      'mile': ['{0}英里', '{0}英里', '{0}mi'],
      'mile-per-hour': ['每小时{0}英里', '{0} mi/h', '{0}mph'],
      'mile-scandinavian': ['{0}斯堪的纳维亚英里', '{0}斯堪的纳维亚英里', '{0}smi'],
      'milliliter': ['{0}毫升', '{0}毫升', '{0}mL'],
      'millimeter': ['{0}毫米', '{0}毫米', '{0}毫米'],
      'millisecond': ['{0}毫秒', '{0}毫秒', '{0}ms'],
      'minute': ['{0}分钟', '{0}分钟', '{0}分钟'],
      'month': ['{0}个月', '{0}个月', '{0}个月'],
      'nanosecond': ['{0}纳秒', '{0}纳秒', '{0}ns'],
      'ounce': ['{0}盎司', '{0} oz', '{0}oz'],
      'percent': ['{0}%', '{0}%', '{0}%'],
      'petabyte': ['{0}拍字节', '{0} PB', '{0} PB'],
      'pound': ['{0}磅', '{0} lb', '{0}#'],
      'second': ['{0}秒钟', '{0}秒', '{0}秒'],
      'stone': ['{0}英石', '{0} st', '{0}st'],
      'terabit': ['{0}太比特', '{0} Tb', '{0} Tb'],
      'terabyte': ['{0}太字节', '{0} TB', '{0} TB'],
      'week': ['{0}周', '{0}周', '{0}周'],
      'yard': ['{0}码', '{0}码', '{0}yd'],
      'meter-per-second': ['每秒{0}米', '{0} m/s', '{0}m/s'],
      'megabyte-per-second': ['{0}兆字节/秒', '{0} MB/秒', '{0} MB/秒'],
      'liter-per-kilometer': ['每公里{0}升', '{0} L/km', '{0}L/km'],
      'year': ['{0}年', '{0}年', '{0}年']
    }
  },
  relative: {
    second: {
      long: ['{0}秒钟后', '{0}秒钟后', '{0}秒钟前', '{0}秒钟前', { 0: '现在' }],
      short: ['{0}秒后', '{0}秒后', '{0}秒前', '{0}秒前', { 0: '现在' }],
      narrow: ['{0}秒后', '{0}秒后', '{0}秒前', '{0}秒前', { 0: '现在' }]
    },
    minute: {
      long: ['{0}分钟后', '{0}分钟后', '{0}分钟前', '{0}分钟前', { 0: '此刻' }],
      short: ['{0}分钟后', '{0}分钟后', '{0}分钟前', '{0}分钟前', { 0: '此刻' }],
      narrow: ['{0}分钟后', '{0}分钟后', '{0}分钟前', '{0}分钟前', { 0: '此刻' }]
    },
    hour: {
      long: ['{0}小时后', '{0}小时后', '{0}小时前', '{0}小时前', { 0: '这一时间 / 此时' }],
      short: ['{0}小时后', '{0}小时后', '{0}小时前', '{0}小时前', { 0: '这一时间 / 此时' }],
      narrow: ['{0}小时后', '{0}小时后', '{0}小时前', '{0}小时前', { 0: '这一时间 / 此时' }]
    },
    day: {
      long: ['{0}天后', '{0}天后', '{0}天前', '{0}天前', { '-2': '前天', '-1': '昨天', 0: '今天', 1: '明天', 2: '后天' }],
      short: ['{0}天后', '{0}天后', '{0}天前', '{0}天前', { '-2': '前天', '-1': '昨天', 0: '今天', 1: '明天', 2: '后天' }],
      narrow: ['{0}天后', '{0}天后', '{0}天前', '{0}天前', { '-2': '前天', '-1': '昨天', 0: '今天', 1: '明天', 2: '后天' }]
    },
    week: {
      long: ['{0}周后', '{0}周后', '{0}周前', '{0}周前', { '-1': '上周', 0: '本周', 1: '下周' }],
      short: ['{0}周后', '{0}周后', '{0}周前', '{0}周前', { '-1': '上周', 0: '本周', 1: '下周' }],
      narrow: ['{0}周后', '{0}周后', '{0}周前', '{0}周前', { '-1': '上周', 0: '本周', 1: '下周' }]
    },
    month: {
      long: ['{0}个月后', '{0}个月后', '{0}个月前', '{0}个月前', { '-1': '上个月', 0: '本月', 1: '下个月' }],
      short: ['{0}个月后', '{0}个月后', '{0}个月前', '{0}个月前', { '-1': '上个月', 0: '本月', 1: '下个月' }],
      narrow: ['{0}个月后', '{0}个月后', '{0}个月前', '{0}个月前', { '-1': '上个月', 0: '本月', 1: '下个月' }]
    },
    quarter: {
      long: ['{0}个季度后', '{0}个季度后', '{0}个季度前', '{0}个季度前', { '-1': '上季度', 0: '本季度', 1: '下季度' }],
      short: ['{0}个季度后', '{0}个季度后', '{0}个季度前', '{0}个季度前', { '-1': '上季度', 0: '本季度', 1: '下季度' }],
      narrow: ['{0}个季度后', '{0}个季度后', '{0}个季度前', '{0}个季度前', { '-1': '上季度', 0: '本季度', 1: '下季度' }]
    },
    year: {
      long: ['{0}年后', '{0}年后', '{0}年前', '{0}年前', { '-1': '去年', 0: '今年', 1: '明年' }],
      short: ['{0}年后', '{0}年后', '{0}年前', '{0}年前', { '-1': '去年', 0: '今年', 1: '明年' }],
      narrow: ['{0}年后', '{0}年后', '{0}年前', '{0}年前', { '-1': '去年', 0: '今年', 1: '明年' }]
    }
  }
})
