#!/bin/bash
# date: -d, -f, -r, -I, -R, --rfc-3339, -u and GNU date's own format
# conversions. Expected output is GNU date 9.4's, except for the wording of
# errors. UTC or a fixed TZ keeps it independent of the machine's time zone.

D=$(mktemp -d) || exit 1
cd "$D" || exit 1
at='2026-03-05 04:07:09.01234'
utc() { date -u "$@" 2>&1; echo "status $?"; }

echo "=== the nanosecond timing idiom"
stamp=$(date +%s%N)
[[ $stamp =~ ^[0-9]{19}$ ]] && echo "seconds and nanoseconds"
(( stamp / 1000000000 - $(date +%s) <= 0 )) && echo "in order"

echo "=== -d with dates and times"
while IFS= read -r text; do
	printf '%-36s %s\n' "$text" "$(date -u -d "$text" '+%F %T.%N %a' 2>&1)"
done <<'DATES'
2026-12-26
20261226
12/26/2026
2026/12/26
26 Dec 2026
26-Dec-2026
December 26, 2026 10pm
Sat Dec 26 10:00:00 UTC 2026
Sat, 26 Dec 2026 10:00:00 +0100
2026-12-26T10:00:00Z
2026-12-26T10:00:00.5+05:30
2026-12-26 10:00 EST
2026-12-26 10:30:15,25 p.m.
1960-02-29
0001-01-01
69-01-01
68-01-01
@1700000000
@-1.5
DATES

echo "=== -d with relative items"
while IFS= read -r text; do
	printf '%-36s %s\n' "$text" "$(date -u -d "$text" '+%F %T' 2>&1)"
done <<'DATES'
2026-01-31 1 month
2026-01-31 1 month ago
2024-02-29 +1 year
2026-12-26 -3 days
2026-12-26 tomorrow
2026-12-26 yesterday
2026-12-26 next week
2026-12-26 2 fortnights ago
2026-12-26 12:00 3 hours 20 minutes ago
2026-12-26 12:00 UTC +2 days
2026-12-26 12:00 +2 days
2026-12-26 1.5 seconds
DATES

echo "=== -d relative to now"
now=$(date +%s)
for text in now today '' yesterday '1 day ago' '-2 hours' '+1 week'; do
	then=$(date -d "$text" +%s)
	case $text in
		'') (( now - then >= 0 && now - then <= 90000 )) && echo "empty: the last midnight" ;;
		*) echo "$text: $(( (then - now + (then >= now ? 7200 : -7200)) / 3600 / 24 )) days" ;;
	esac
done
[ "$(date -d 'next friday' +%a)" = Fri ] && echo "next friday is a Friday"
[ "$(date -d 'last mon' '+%a %T')" = "Mon 00:00:00" ] && echo "last mon is a Monday at midnight"
[ "$(date -d "$(date)" +%s)" -le "$(date +%s)" ] && echo "date reads its own output"
[ "$(date -d "$(date -R -d @1700000000)" +%s)" = 1700000000 ] && echo "and that of -R"

echo "=== dates that are none"
for text in bogus 2026-02-30 2026-13-01 '25:00' '10:60' '10:00 11:00' 'mon tue' '0pm' \
	'2026-12-26T10' '@' '@1 day' '99999999999999999999 days' '1.5 hours'; do
	date -u -d "$text"; echo "status $?"
done

echo "=== output formats"
utc -d "$at"
utc -d "$at" -R
utc -d "$at" --rfc-email
utc -d "$at" -I
for precision in date hours minutes seconds ns h; do utc -d "$at" "-I$precision"; done
utc -d "$at" --iso-8601=ns
for precision in date seconds ns; do utc -d "$at" --rfc-3339=$precision; done
utc --iso-8601=weeks

echo "=== conversions"
for f in a A b B c C d D e F g G h H I j k l m M n N p P q r R s S t T u U V w W x X y Y z :z \
	::z :::z Z %; do
	printf '%s=[%s]\n' "$f" "$(date -u -d "$at" "+%$f|")"
done | tr '\n\t' '~>'
echo

echo "=== flags, widths and modifiers"
for f in -d _d 5d _5d 05d -5d -m _j -j 0e -e 0k -l ^a '#a' ^b '#p' '#Z' 10A -10A 010A ^10B 3N 6N \
	-N 12N _12N -3N 6Y _6Y +6Y +Y 5C 12F _12F +12F -F 12T 30c ^c 15s _15s 3q 10z _10z -z 10:z \
	-:z Ey Od OY EH 5% i 5i :Y _; do
	printf '%s=[%s]\n' "$f" "$(date -u -d "$at" "+%$f")"
done
date -u -d '12026-01-01' '+%Y %+Y %F %C %+C'
date -u -d '2027-01-01' '+%G-W%V-%u %g %U %W'
date -u -d '2024-12-30' '+%G-W%V-%u %g %U %W %j'
date -u -d "$at" 'no plus'; echo "status $?"
date -u -d "$at" '+100%'

echo "=== the zone"
TZ=EST5EDT "$BASH" -c '
	date -d @1700000000
	date -d @1690000000 "+%F %T %Z %z %:z %:::z"
	date -d "2023-07-22 00:26:40 EDT" +%s
	date -d "2023-07-22 00:26:40 EST" +%s
	date -d "2023-03-12 02:30"
	date -u -d @1700000000'
[ "$(date +%Z | tr -d 'A-Z0-9+-')" = "" ] && echo "%Z is an abbreviation"

echo "=== -r and -f"
touch -d '2023-11-14 22:13:20.25Z' file
date -u -r file '+%F %T.%2N'
date -u --reference=missing; echo "status $?"
printf '2026-01-01\r\nnonsense\n@0' > list
date -u -f list +%F; echo "status $?"
date -u -f - +%F < list 2>/dev/null; echo "status $?"
date -u -f missing; echo "status $?"

echo "=== mistakes are errors"
date --bogus; echo "status $?"
date -Z; echo "status $?"
date -d; echo "status $?"
date -d @0 -r file; echo "status $?"
date -R -I; echo "status $?"
date -R +%F; echo "status $?"
date +%F +%T; echo "status $?"
date 2026-12-26; echo "status $?"
date -d @0 today; echo "status $?"
date -s '2026-12-26'; echo "status $?"
date 010112002026; echo "status $?"

cd / && rm -rf "$D"
