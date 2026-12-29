#!/bin/bash
# The text commands on inputs larger than their blocks, and where a rewrite for
# speed could differ from GNU: ties, NUL bytes, missing final newlines, early exits.
export LC_ALL=C
work=$(mktemp -d)
cd "$work" || exit 1

seq 1 30000 | awk '{ printf "%s w%d  %d.%d\t%s\n", ($1 * 7919) % 30011, $1 % 97, $1 % 13, $1 % 7, ($1 % 5 ? "Mixed Case" : "") }' > big
tr '\t' ' ' < big | sed 's/ *$//' > spaced
printf 'b 2\na 10\nB 2\na 9\n\nc' > small
printf 'one\0two\0one\0three' > zeros
printf 'pear 3K\napple 2M\nfig 900\nkiwi 1G\n' > sizes
printf 'v1.10\nv1.9\nv1.2.3\nv1.2\n1:2\n' > versions

echo "== sort"
for options in '' -r -u -f -n -g -h -V -d -b -s -k2 -k2,2n '-k2,2 -k1,1nr' '-t. -k2' '-k3,3g -s' '-fu' '-n -u'; do
    printf '%s: ' "$options"
    sort $options big | cksum
done
sort small
sort -f small
sort -k2,2h sizes
sort -V versions
sort -z zeros | tr '\0' '\n'; echo
sort -c big 2> /dev/null; echo "check $?"

echo "== filters"
for command in 'uniq -c' 'uniq -D -w1' 'cut -c3-9' 'cut -d. -f2' 'cut -b2-' \
        'expand -t 5' 'unexpand -a' 'unexpand' 'rev' 'tac' 'tac -s w' 'nl -ba' 'cat -A' 'cat -n' 'cat -s' \
        'cat -b' 'tr a-y b-z' 'tr -d 0-4' 'tr -s 0-9' 'tr -cd w' 'paste - - -' 'paste -s -d,' 'comm - big' \
        'od' 'od -c' 'od -An -tx1' 'od -a' 'od -tu2 -w10' 'cksum' 'base32' 'strings -n 6' \
        'grep -n 7' 'grep -o w1' 'grep -c w' 'sed s/w/W/' 'sed -n $=' 'sed $!N;s/\n/+/'; do
    printf '%s: ' "$command"
    $command < big | cksum
done
fold -w 17 spaced | cksum
fold -s -w 12 spaced | cksum
paste big small big | cksum
join -j 2 <(sort -k2,2 spaced | head -n 900) <(sort -u -k2,2 spaced) | cksum
join -a1 -a2 -e none -o 0,1.2,2.2 <(sort small) <(sort sizes)
seq 2000 | awk '{ print $1, $1 + 1 }' | tsort | cksum
split -l 7000 big part_ && cat part_* | cmp - big && ls part_*

echo "== seq"
seq 98 102 | paste -s
seq -3 2 | paste -s
seq -w 8 11 | paste -s
seq 0 0.25 1 | paste -s
seq 9999998 10000001 | paste -s

echo "== awk and sed"
awk '{ print $2, NF }' big | cksum
awk -F. '{ $2 = "x"; print; n += $1 } END { print n }' big | cksum
awk '{ n = split($0, part, /[ \t]+/); total += n; $5 = ""; print NF } END { print total }' big | cksum
awk '{ print $1, NF; NF = 1; print }' small
sed -n '$p' small big | cut -c1-20
sed -s -n '$=' small big

echo "== no newline at the end"
for command in 'sort' 'uniq' 'cut -c1' 'fold -w 1' 'rev' 'nl' 'sed s/x/y/' 'cat -A' 'expand' 'paste' 'tac'; do
    printf 'x\ny' | $command | od -An -c
done

echo "== the reader leaves early"
for command in 'cat' 'cut -c1' 'comm - /dev/null' 'fold' 'rev' 'nl' 'expand' 'unexpand' 'sed p' 'awk 1' 'tr y z' 'paste -'; do
    yes | $command | head -n 1
done

echo "== the reader of the same input goes on after sed"
{ sed 1q; head -n 1; } < <(printf 'a\nb\n') | head -n 1

cd / && rm -rf "$work"
