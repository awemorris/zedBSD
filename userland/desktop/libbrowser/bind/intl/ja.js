// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The locale data of Japanese, which bind/prelude/intl.js reads (see en.js for the form).
({
  regions: 'JP',
  hourCycle: 'h23',
  hourCycle12: 'h12',
  hourCycle24: 'h23',
  dates: {
    months: {
      long: ['1月', '2月', '3月', '4月', '5月', '6月', '7月', '8月', '9月', '10月', '11月', '12月'],
      short: ['1月', '2月', '3月', '4月', '5月', '6月', '7月', '8月', '9月', '10月', '11月', '12月'],
      narrow: ['1', '2', '3', '4', '5', '6', '7', '8', '9', '10', '11', '12']
    },
    weekdays: {
      long: ['日曜日', '月曜日', '火曜日', '水曜日', '木曜日', '金曜日', '土曜日'],
      short: ['日', '月', '火', '水', '木', '金', '土'],
      narrow: ['日', '月', '火', '水', '木', '金', '土']
    },
    dayPeriods: { am: '午前', pm: '午後' },
    eras: { long: ['紀元前', '西暦'], short: ['紀元前', '西暦'], narrow: ['BC', 'AD'] },
    dateStyles: { full: 'y年M月d日EEEE', long: 'y年M月d日', medium: 'y/MM/dd', short: 'y/MM/dd' },
    timeStyles: { full: 'H時mm分ss秒 zzzz', long: 'H:mm:ss z', medium: 'H:mm:ss', short: 'H:mm' },
    dateTime: { full: '{1} {0}', long: '{1} {0}', medium: '{1} {0}', short: '{1} {0}' },
    skeletons: {
      G: 'G', y: 'y年', M: 'M月', E: 'ccc', d: 'd日',
      Gy: 'Gy年', GyMd: 'Gy/M/d', GyMMM: 'Gy年M月', GyMMMd: 'Gy年M月d日', GyMMMEd: 'Gy年M月d日(E)',
      yM: 'y/M', yMd: 'y/M/d', yMEd: 'y/M/d(E)', yMMM: 'y年M月', yMMMd: 'y年M月d日', yMMMEd: 'y年M月d日(E)', yMMMM: 'y年M月',
      yMEEEEd: 'y/M/dEEEE', yMMMEEEEd: 'y年M月d日EEEE',
      Md: 'M/d', MEd: 'M/d(E)', MMM: 'M月', MMMd: 'M月d日', MMMEd: 'M月d日(E)', MMMMd: 'M月d日',
      MEEEEd: 'M/dEEEE', MMMEEEEd: 'M月d日EEEE',
      Ed: 'd日(E)', EEEEd: 'd日EEEE',
      h: 'aK時', H: 'H時', m: 'm', s: 's', S: 'S', z: 'z',
      hm: 'aK:mm', Hm: 'H:mm', hms: 'aK:mm:ss', Hms: 'H:mm:ss', ms: 'mm:ss',
      hmv: 'aK:mm v', Hmv: 'H:mm v', hmsv: 'aK:mm:ss v', Hmsv: 'H:mm:ss v', hv: 'aK時 v', Hv: 'H時 v',
      Ehm: 'aK:mm (E)', EHm: 'H:mm (E)', Ehms: 'aK:mm:ss (E)', EHms: 'H:mm:ss (E)', Eh: 'aK時 (E)'
    },
    fieldNames: { G: '時代', y: '年', M: '月', E: '曜日', d: '日', h: '時', H: '時', m: '分', s: '秒', S: '秒未満', z: 'タイムゾーン' }
  },
  zones: {
    gmt: 'GMT{0}',
    gmtZero: 'GMT',
    utcShort: 'UTC',
    utcLong: '協定世界時',
    zeroShort: 'GMT+0',
    zeroLong: 'グリニッジ標準時',
    short: { 'Asia/Tokyo': 'JST' },
    long: { 'Asia/Tokyo': '日本標準時' }
  }
})
