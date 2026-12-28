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
user の `~/Documents/Calendar` を消す。App Home から Calendar を開く（`CALENDAR READY`、`CALENDAR CELL today x= y= width= height=`）。

## 操作と確認
1. 操作: 右の panel の Work の card を今日の cell へ mouse で drag。
   確認事項: その場での保存と編集。正解: `CALENDAR DROP list=Work date=<今日>`、`CALENDAR EVENT added index=N list=Work date=<今日> all_day=1 start=540 end=600 error=0`、`CALENDAR EDIT open index=N memo=0`、知らせ「Added to <月> <日>.」、panel に「Edit Event」の form（題「New Work Event」が全部選ばれて入力できる、All day、Work、Delete・Cancel・Save）、今日の cell に pill、`~/Documents/Calendar/Work/` に `SUMMARY:New Work Event` と `DTSTART;VALUE=DATE:` の .ics が 1 つ。確認方法: log、target の file、撮影。
2. 操作: Cancel。
   確認事項: 予定が残る。正解: `CALENDAR EDIT cancel`、.ics と今日の cell の pill はそのまま。確認方法: log、target の file、撮影。
3. 操作: 今日の cell の予定の pill を double click（ws155-p006）、編集の画面を撮ってから Cancel。
   確認事項: 既存の予定の編集。正解: `CALENDAR EDIT open index=N memo=0`、panel に「Edit Event」の form（題「New Work Event」、All day、Work、Delete・Cancel・Save）、Cancel で `CALENDAR EDIT cancel`（file は変わらない）。確認方法: log、撮影。
4. 操作: 今日の cell の pill の下（予定の無い所、cell の下端の 10 px 上）を 1 回 click、撮ってから Cancel（ws155-p006）。
   確認事項: 予定の無い所の click で新規作成。正解: `CALENDAR BLANK date=<今日> mode=Month`、`CALENDAR EDIT new list=Work`、panel に「New Event」の form（題「New Work Event」、From 09:00 to 10:00）、Cancel で `CALENDAR EDIT cancel`（file は増えない）。確認方法: log、撮影。
5. 操作: Calendar を閉じ、画面右上の時計を click。
   確認事項: 時計から開く。正解: `KWL HOME open name=Calendar via=clock`、`CALENDAR READY`。確認方法: log、撮影。

## 合格
1〜5 の正解。

## 注記
助け: `plan/tools/aat/scenarios/helpers_calendar.py`（前後に folder を消す）。
