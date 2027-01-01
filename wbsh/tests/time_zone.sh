#!/bin/bash
# TZ decides local time in every built-in command, not only in programs the
# shell starts: POSIX rules, names of the tz database, and none at all.

at() { TZ=$1 date -d @"$2" '+%F %T %z %Z'; }
SUMMER=1720000000 WINTER=1700000000

echo "=== rules"
for zone in UTC UTC0 EST5EDT JST-9 '<+0330>-3:30' UTC+3 'CET-1CEST,M3.5.0,M10.5.0/3' \
	'NZST-12NZDT,M9.5.0,M4.1.0/3'; do
	echo "$zone: $(at "$zone" $SUMMER) / $(at "$zone" $WINTER)"
done

echo "=== names"
for zone in Europe/Prague America/New_York Asia/Kolkata Australia/Sydney America/Sao_Paulo CET EST; do
	echo "$zone: $(at "$zone" $SUMMER) / $(at "$zone" $WINTER)"
done

echo "=== no zone at all is UTC, under the name it gave"
at Nowhere $WINTER
at '' $WINTER

echo "=== the clocks change"
at Europe/Prague 1711846799
at Europe/Prague 1711846800
at EST5EDT,J60,J300 1709182800
at EST5EDT,J60,J300 1709308800
TZ=Europe/Prague date -d '2024-03-31 03:00' +%s
TZ=Asia/Tokyo date -d '2024-01-01 12:00' +%s
TZ=America/New_York date -d '1970-01-01' +%s
TZ=EST5EDT date -d '2100-07-01' +%s

echo "=== exported, unexported and gone"
(export TZ=Asia/Tokyo; date -d @0 +%H; printf '%(%H)T\n' 0; unset TZ; export TZ=UTC; date -d @0 +%H)
export TZ=UTC
date -d @0 +%H
unset TZ
[ "$(date -d @0 +%s)" = 0 ] && echo "the system's zone again"

echo "=== other commands"
cd "$(mktemp -d)" || exit 1
TZ=UTC touch -d '2024-05-06 07:08' file
TZ=UTC ls -l --time-style=+%H:%M file | grep -o '[0-9]*:[0-9]*'
TZ=Asia/Tokyo ls -l --time-style=+%H:%M file | grep -o '[0-9]*:[0-9]*'
TZ=Asia/Tokyo find file -printf '%TH:%TM\n'
TZ=Asia/Tokyo stat -c %y file
tar cf file.tar file
TZ=Asia/Tokyo tar tvf file.tar | grep -o '[0-9-]* [0-9]*:[0-9]*'
TZ=UTC find . -name file -newermt '2024-05-06 07:07' ! -newermt '2024-05-06 07:09'
TZ=Asia/Tokyo find . -name file -newermt '2024-05-06 07:07' ! -newermt '2024-05-06 07:09'
TZ=Asia/Tokyo jq -n '0 | strflocaltime("%H %Z")'
