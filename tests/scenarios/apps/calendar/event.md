---
id: apps.calendar.event
title: Calendar で予定を足して保存し、system bar の時計から開く
status: active
areas: [calendar, compositor]
paths: [userland/desktop/calendar/, userland/desktop/wayland/shell.c, userland/desktop/wayland/home.c]
machine: either
human: look
since: ws155
---

## 目的
予定が `~/Documents/Calendar` に iCalendar の file として残り、月の表示の予定の pill の double click で編集の画面が、予定の無い所の click で新規作成の画面が開き、system bar の時計で Calendar が開くことを確かめる（WS155 p002〜p004・p006）。

## 準備
user の `~/Documents/Calendar` を消す。Text Editor も開き、次の 2 行を入力して置く: `1/8 14:00-15:30 会議` と `場所: 本社`、別の段落に `team dinner`。App Home から Calendar を開く（`CALENDAR READY`、`CALENDAR CELL today x= y= width= height=`）。

## 操作と確認
1. 操作: 右の panel の Work の card を今日の cell へ mouse で drag。
   確認事項: その場での保存と編集。正解: `CALENDAR DROP list=Work date=<今日>`、`CALENDAR EVENT added index=N list=Work date=<今日> all_day=1 start=540 end=600 error=0`、`CALENDAR EDIT open index=N memo=0`、知らせ「Added to <月> <日>.」、panel に「Edit Event」の form（題「New Work Event」が全部選ばれて入力できる、All day、Work、Delete・Cancel・Save）、今日の cell に pill、`~/Documents/Calendar/Work/` に `SUMMARY:New Work Event` と `DTSTART;VALUE=DATE:` の .ics が 1 つ。確認方法: log、target の file、撮影。
2. 操作: Cancel。
   確認事項: 予定が残る。正解: `CALENDAR EDIT cancel`、.ics と今日の cell の pill はそのまま。確認方法: log、target の file、撮影。
3. 操作: 今日の cell の予定の pill を double click（ws155-p006）、編集の画面を撮ってから Cancel。
   確認事項: 既存の予定の編集。正解: `CALENDAR EDIT open index=N memo=0`、panel に「Edit Event」の form（題「New Work Event」、日付、All day、Details、Work、Delete・Cancel・Save）、Cancel で `CALENDAR EDIT cancel`（file は変わらない）。確認方法: log、撮影。
4. 操作: 今日の cell の pill の下（予定の無い所、cell の下端の 10 px 上）を 1 回 click、撮ってから Cancel（ws155-p006）。
   確認事項: 予定の無い所の click で新規作成。正解: `CALENDAR BLANK date=<今日> mode=Month`、`CALENDAR EDIT new list=Work`、panel に「New Event」の form（題「New Work Event」、日付、From 09:00 to 10:00、Details）、Cancel で `CALENDAR EDIT cancel`（file は増えない）。確認方法: log、撮影。
5. 操作: Text Editor の 1・2 行目を選び、Calendar の明日の cell へ drag して離す。
   確認事項: その日の予定と詳細。正解: `CALENDAR DND over taken=1`、`CALENDAR DND drop cell=1 date=1 time=1 cut=0`、`CALENDAR EVENT added index=N list=Work date=<明日> all_day=0 start=840 end=930 error=0`、`CALENDAR EDIT open index=N memo=0`、form の題「1/8 14:00-15:30 会議」と Details の 2 行、.ics に `DESCRIPTION:`。確認方法: log、target の file、撮影。
6. 操作: Cancel し、同じ 2 行を Calendar の sidebar へ drag して離す。
   確認事項: 文の日付の予定。正解: drag の途中に「Drop to use the date in the text」、`CALENDAR DND drop cell=0 date=1 time=1 cut=0`、`date=<次の 1 月 8 日>` の予定、その月が表示される。確認方法: log、撮影。
7. 操作: Cancel し、`team dinner` を sidebar へ drag して離す。
   確認事項: 日付の無い文。正解: `CALENDAR DND drop cell=0 date=0 time=0 cut=0`、`CALENDAR EDIT text list=Work`、知らせ「No date was found in the text. Set the date and save.」、日付の欄が全部選ばれている、.ics は増えない。Cancel で閉じる。確認方法: log、target の file、撮影。
8. 操作: Files の file と Browser App の頁の画像を、Calendar の cell へ drag して離す。
   確認事項: 文でない物は受けない。正解: drag の印が「受けない」、`CALENDAR DND over taken=0`、予定は増えない。確認方法: log、撮影。
9. 操作: Calendar を閉じ、画面右上の時計を click。
   確認事項: 時計から開く。正解: `KWL HOME open name=Calendar via=clock`、`CALENDAR READY`。確認方法: log、撮影。

## 合格
1〜9 の正解。

## 注記
助け: `plan/tools/aat/scenarios/helpers_calendar.py`（前後に folder を消す）。
