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
    // The names of the metazones: [standard, daylight saving].  A zone without a short name is written as its offset.
    short: { 'japan': ['JST', 'JDT'] },
    long: {
      'alaska': ['アラスカ標準時', 'アラスカ夏時間'],
      'australian-eastern': ['オーストラリア東部標準時', 'オーストラリア東部夏時間'],
      'australian-western': ['オーストラリア西部標準時', 'オーストラリア西部夏時間'],
      'brasilia': ['ブラジリア標準時', 'ブラジリア夏時間'],
      'central': ['米国中部標準時', '米国中部夏時間'],
      'central-european': ['中央ヨーロッパ標準時', '中央ヨーロッパ夏時間'],
      'china': ['中国標準時', '中国夏時間'],
      'eastern': ['米国東部標準時', '米国東部夏時間'],
      'eastern-european': ['東ヨーロッパ標準時', '東ヨーロッパ夏時間'],
      'gulf': ['湾岸標準時', '湾岸夏時間'],
      'hawaii': ['ハワイ・アリューシャン標準時', 'ハワイ・アリューシャン夏時間'],
      'hong-kong': ['香港標準時', '香港夏時間'],
      'india': ['インド標準時', 'インド夏時間'],
      'indochina': ['インドシナ時間', 'インドシナ時間'],
      'japan': ['日本標準時', '日本夏時間'],
      'korea': ['韓国標準時', '韓国夏時間'],
      'london': ['グリニッジ標準時', '英国夏時間'],
      'moscow': ['モスクワ標準時', 'モスクワ夏時間'],
      'mountain': ['米国山岳標準時', '米国山岳夏時間'],
      'new-zealand': ['ニュージーランド標準時', 'ニュージーランド夏時間'],
      'pacific': ['米国太平洋標準時', '米国太平洋夏時間'],
      'singapore': ['シンガポール標準時', 'シンガポール夏時間'],
      'south-africa': ['南アフリカ標準時', '南アフリカ夏時間'],
      'taipei': ['台湾標準時', '台湾夏時間']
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
    compactShort: [[4, '0万'], [8, '0億'], [12, '0兆'], [16, '0京']],
    compactLong: [
      [4, { other: '0万' }], [8, { other: '0億' }], [12, { other: '0兆' }], [16, { other: '0京' }]
    ]
  },
  currencies: {
    symbols: {
      AUD: 'A$', BRL: 'R$', CAD: 'CA$', CNY: '元', EUR: '€', GBP: '£', HKD: 'HK$', ILS: '₪', INR: '₹', JPY: '￥', KRW: '₩', MXN: 'MX$', NZD: 'NZ$',
      TWD: 'NT$', USD: '$', VND: '₫', XAF: 'FCFA', XCD: 'EC$', XOF: 'F\u202fCFA', XPF: 'CFPF'
    },
    narrow: {
      AFN: '؋', AMD: '֏', AOA: 'Kz', ARS: '$', AUD: '$', AZN: '₼', BAM: 'KM', BBD: '$', BDT: '৳', BMD: '$', BND: '$', BOB: 'Bs', BSD: '$', BWP: 'P',
      BYN: 'р.', BZD: '$', CAD: '$', CLP: '$', CNY: '￥', COP: '$', CRC: '₡', CUC: '$', CUP: '$', CZK: 'Kč', DKK: 'kr', DOP: '$', EGP: 'E£', FJD: '$',
      FKP: '£', GEL: '₾', GHS: 'GH₵', GIP: '£', GNF: 'FG', GTQ: 'Q', GYD: '$', HKD: '$', HNL: 'L', HRK: 'kn', HUF: 'Ft', IDR: 'Rp', ISK: 'kr',
      JMD: '$', KGS: '⃀', KHR: '៛', KMF: 'CF', KPW: '₩', KYD: '$', KZT: '₸', LAK: '₭', LBP: 'L£', LKR: 'Rs', LRD: '$', MGA: 'Ar', MMK: 'K', MNT: '₮',
      MUR: 'Rs', MXN: '$', MYR: 'RM', NAD: '$', NGN: '₦', NIO: 'C$', NOK: 'kr', NPR: 'Rs', NZD: '$', PHP: '₱', PKR: 'Rs', PLN: 'zł', PYG: '₲',
      RON: 'レイ', RUB: '₽', RWF: 'RF', SBD: '$', SEK: 'kr', SGD: '$', SHP: '£', SRD: '$', SSP: '£', STN: 'Db', SYP: '£', THB: '฿', TOP: 'T$', TRY: '₺',
      TTD: '$', TWD: '$', UAH: '₴', UYU: '$', XCD: '$', ZAR: 'R', ZMW: 'ZK'
    },
    names: {
      AED: 'UAE ディルハム', AFN: 'アフガニスタン アフガニー', ALL: 'アルバニア レク', AMD: 'アルメニア ドラム', ANG: 'オランダ領アンティル ギルダー', AOA: 'アンゴラ クワンザ', ARS: 'アルゼンチン ペソ',
      AUD: 'オーストラリア ドル', AWG: 'アルバ フロリン', AZN: 'アゼルバイジャン マナト', BAM: 'ボスニア・ヘルツェゴビナ 兌換マルク (BAM)', BBD: 'バルバドス ドル', BDT: 'バングラデシュ タカ', BGN: 'ブルガリア 新レフ',
      BHD: 'バーレーン ディナール', BIF: 'ブルンジ フラン', BMD: 'バミューダ ドル', BND: 'ブルネイ ドル', BOB: 'ボリビア ボリビアーノ', BRL: 'ブラジル レアル', BSD: 'バハマ ドル', BTN: 'ブータン ニュルタム',
      BWP: 'ボツワナ プラ', BYN: 'ベラルーシ ルーブル', BZD: 'ベリーズ ドル', CAD: 'カナダ ドル', CDF: 'コンゴ フラン', CHF: 'スイス フラン', CLP: 'チリ ペソ', CNY: '中国人民元', COP: 'コロンビア ペソ',
      CRC: 'コスタリカ コロン', CUC: 'キューバ 兌換ペソ', CUP: 'キューバ ペソ', CVE: 'カーボベルデ エスクード', CZK: 'チェコ コルナ', DJF: 'ジブチ フラン', DKK: 'デンマーク クローネ', DOP: 'ドミニカ ペソ',
      DZD: 'アルジェリア ディナール', EGP: 'エジプト ポンド', ERN: 'エリトリア ナクファ', ETB: 'エチオピア ブル', EUR: 'ユーロ', FJD: 'フィジー ドル', FKP: 'フォークランド（マルビナス）諸島 ポンド', GBP: '英国ポンド',
      GEL: 'ジョージア ラリ', GHS: 'ガーナ セディ', GIP: 'ジブラルタル ポンド', GMD: 'ガンビア ダラシ', GNF: 'ギニア フラン', GTQ: 'グアテマラ ケツァル', GYD: 'ガイアナ ドル', HKD: '香港ドル',
      HNL: 'ホンジュラス レンピラ', HRK: 'クロアチア クーナ', HTG: 'ハイチ グールド', HUF: 'ハンガリー フォリント', IDR: 'インドネシア ルピア', ILS: 'イスラエル新シェケル', INR: 'インド ルピー',
      IQD: 'イラク ディナール', IRR: 'イラン リアル', ISK: 'アイスランド クローナ', JMD: 'ジャマイカ ドル', JOD: 'ヨルダン ディナール', JPY: '円', KES: 'ケニア シリング', KGS: 'キルギス ソム',
      KHR: 'カンボジア リエル', KMF: 'コモロ フラン', KPW: '北朝鮮ウォン', KRW: '韓国ウォン', KWD: 'クウェート ディナール', KYD: 'ケイマン諸島 ドル', KZT: 'カザフスタン テンゲ', LAK: 'ラオス キープ',
      LBP: 'レバノン ポンド', LKR: 'スリランカ ルピー', LRD: 'リベリア ドル', LSL: 'レソト ロティ', LYD: 'リビア ディナール', MAD: 'モロッコ ディルハム', MDL: 'モルドバ レイ', MGA: 'マダガスカル アリアリ',
      MKD: 'マケドニア デナル', MMK: 'ミャンマー チャット', MNT: 'モンゴル トグログ', MOP: 'マカオ パタカ', MRU: 'モーリタニア ウギア', MUR: 'モーリシャス ルピー', MVR: 'モルディブ ルフィア', MWK: 'マラウィ クワチャ',
      MXN: 'メキシコ ペソ', MYR: 'マレーシア リンギット', MZN: 'モザンビーク メティカル', NAD: 'ナミビア ドル', NGN: 'ナイジェリア ナイラ', NIO: 'ニカラグア コルドバ オロ', NOK: 'ノルウェー クローネ',
      NPR: 'ネパール ルピー', NZD: 'ニュージーランド ドル', OMR: 'オマーン リアル', PAB: 'パナマ バルボア', PEN: 'ペルー ソル', PGK: 'パプアニューギニア キナ', PHP: 'フィリピン ペソ', PKR: 'パキスタン ルピー',
      PLN: 'ポーランド ズウォティ', PYG: 'パラグアイ グアラニ', QAR: 'カタール リアル', RON: 'ルーマニア レイ', RSD: 'セルビア ディナール', RUB: 'ロシア ルーブル', RWF: 'ルワンダ フラン', SAR: 'サウジ リヤル',
      SBD: 'ソロモン諸島 ドル', SCR: 'セーシェル ルピー', SDG: 'スーダン ポンド', SEK: 'スウェーデン クローナ', SGD: 'シンガポール ドル', SHP: 'セントヘレナ ポンド', SLL: 'シエラレオネ レオン (1964—2022)',
      SOS: 'ソマリア シリング', SRD: 'スリナム ドル', SSP: '南スーダン ポンド', STN: 'サントメ・プリンシペ ドブラ', SVC: 'エルサルバドル コロン', SYP: 'シリア ポンド', SZL: 'スワジランド リランゲニ',
      THB: 'タイ バーツ', TJS: 'タジキスタン ソモニ', TMT: 'トルクメニスタン マナト', TND: 'チュニジア ディナール', TOP: 'トンガ パ・アンガ', TRY: 'トルコ リラ', TTD: 'トリニダード・トバゴ ドル', TWD: '新台湾ドル',
      TZS: 'タンザニア シリング', UAH: 'ウクライナ フリヴニャ', UGX: 'ウガンダ シリング', USD: '米ドル', UYU: 'ウルグアイ ペソ', UZS: 'ウズベキスタン スム', VES: 'ベネズエラ ボリバル', VND: 'ベトナム ドン',
      VUV: 'バヌアツ バツ', WST: 'サモア タラ', XAF: '中央アフリカ CFA フラン', XCD: '東カリブ ドル', XDR: '特別引き出し権', XOF: '西アフリカ CFA フラン', XPF: 'CFP フラン', XSU: 'スクレ',
      YER: 'イエメン リアル', ZAR: '南アフリカ ランド', ZMW: 'ザンビア クワチャ', ZWL: 'ジンバブエ ドル (2009)'
    }
  },
  plurals: {
    cardinalCategories: ['other'],
    ordinalCategories: ['other'],
    cardinal: function () { return 'other'; },
    ordinal: function () { return 'other'; }
  },
  relative: {
    second: {
      long: ['{0} 秒後', '{0} 秒後', '{0} 秒前', '{0} 秒前', { 0: '今' }],
      short: ['{0} 秒後', '{0} 秒後', '{0} 秒前', '{0} 秒前', { 0: '今' }],
      narrow: ['{0}秒後', '{0}秒後', '{0}秒前', '{0}秒前', { 0: '今' }]
    },
    minute: {
      long: ['{0} 分後', '{0} 分後', '{0} 分前', '{0} 分前', { 0: '1 分以内' }],
      short: ['{0} 分後', '{0} 分後', '{0} 分前', '{0} 分前', { 0: '1 分以内' }],
      narrow: ['{0}分後', '{0}分後', '{0}分前', '{0}分前', { 0: '1 分以内' }]
    },
    hour: {
      long: ['{0} 時間後', '{0} 時間後', '{0} 時間前', '{0} 時間前', { 0: '1 時間以内' }],
      short: ['{0} 時間後', '{0} 時間後', '{0} 時間前', '{0} 時間前', { 0: '1 時間以内' }],
      narrow: ['{0}時間後', '{0}時間後', '{0}時間前', '{0}時間前', { 0: '1 時間以内' }]
    },
    day: {
      long: ['{0} 日後', '{0} 日後', '{0} 日前', '{0} 日前', { '-2': '一昨日', '-1': '昨日', 0: '今日', 1: '明日', 2: '明後日' }],
      short: ['{0} 日後', '{0} 日後', '{0} 日前', '{0} 日前', { '-2': '一昨日', '-1': '昨日', 0: '今日', 1: '明日', 2: '明後日' }],
      narrow: ['{0}日後', '{0}日後', '{0}日前', '{0}日前', { '-2': '一昨日', '-1': '昨日', 0: '今日', 1: '明日', 2: '明後日' }]
    },
    week: {
      long: ['{0} 週間後', '{0} 週間後', '{0} 週間前', '{0} 週間前', { '-1': '先週', 0: '今週', 1: '来週' }],
      short: ['{0} 週間後', '{0} 週間後', '{0} 週間前', '{0} 週間前', { '-1': '先週', 0: '今週', 1: '来週' }],
      narrow: ['{0}週間後', '{0}週間後', '{0}週間前', '{0}週間前', { '-1': '先週', 0: '今週', 1: '来週' }]
    },
    month: {
      long: ['{0} か月後', '{0} か月後', '{0} か月前', '{0} か月前', { '-1': '先月', 0: '今月', 1: '来月' }],
      short: ['{0} か月後', '{0} か月後', '{0} か月前', '{0} か月前', { '-1': '先月', 0: '今月', 1: '来月' }],
      narrow: ['{0}か月後', '{0}か月後', '{0}か月前', '{0}か月前', { '-1': '先月', 0: '今月', 1: '来月' }]
    },
    quarter: {
      long: ['{0} 四半期後', '{0} 四半期後', '{0} 四半期前', '{0} 四半期前', { '-1': '前四半期', 0: '今四半期', 1: '翌四半期' }],
      short: ['{0} 四半期後', '{0} 四半期後', '{0} 四半期前', '{0} 四半期前', { '-1': '前四半期', 0: '今四半期', 1: '翌四半期' }],
      narrow: ['{0}四半期後', '{0}四半期後', '{0}四半期前', '{0}四半期前', { '-1': '前四半期', 0: '今四半期', 1: '翌四半期' }]
    },
    year: {
      long: ['{0} 年後', '{0} 年後', '{0} 年前', '{0} 年前', { '-1': '昨年', 0: '今年', 1: '来年' }],
      short: ['{0} 年後', '{0} 年後', '{0} 年前', '{0} 年前', { '-1': '昨年', 0: '今年', 1: '来年' }],
      narrow: ['{0}年後', '{0}年後', '{0}年前', '{0}年前', { '-1': '昨年', 0: '今年', 1: '来年' }]
    }
  }
})
