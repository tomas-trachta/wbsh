#!/bin/bash
# diff: the option table, whitespace / case / blank-line options, the
# missing-newline marker, output styles, directories, large inputs, and
# round trips through patch.

work=$(mktemp -d)
trap 'cd /; rm -rf "$work"' EXIT
cd "$work" || exit 1

# Header time stamps are the files' own; cut them for a fixed output. A CR
# would not survive in the expected file, so it is shown as ~.
tab=$'\t'
t() {
    echo "\$ diff $*"
    diff "$@" 2>&1 | sed -E "s/$tab[0-9]{4}-[0-9-]+ [0-9:.]+ [+-][0-9]{4}//" | tr '\r' '~'
    echo "status ${PIPESTATUS[0]}"
}

seq_lines() {
    seq "$1" "$2" | sed 's/^/line /'
}

printf 'a\nb' > cut
printf 'a\nb\n' > whole
printf 'a\nc\nd  e\n' > x
printf 'A\nc\nd e' > y
: > empty

echo "=== the last line has no newline"
t cut whole
t whole cut
t -u cut whole
t -u whole cut
t -c cut whole
t -y -W 40 cut whole
t cut cut
t -u empty cut
t -u cut empty
t -c empty whole

echo "=== whitespace, case, blank lines"
printf ' a\nb \nc\td\n' > w1
printf '  a\nb\nc       d\n' > w2
printf 'a\n\n\nb\n' > blanks
printf 'a\r\nb\r\n' > crlf
t w1 w2
t -b w1 w2
t -w w1 w2
t -Z w1 w2
t -E w1 w2
t -i x y
t -iw x y
t -iwB x y
t -b cut whole
t -B cut whole
t blanks whole
t -B blanks whole
t -q -B blanks whole
t -u -B blanks x
t crlf whole
t --strip-trailing-cr crlf whole
t -b crlf whole
t -I '^b' x whole
t -I '^[bcd]' whole x
t --ignore-matching-lines='^[bcd]' whole x

echo "=== output styles"
{ seq_lines 1 9; echo old; seq_lines 11 30; } > p
{ seq_lines 1 9; echo new; seq_lines 11 24; echo more; seq_lines 25 30; } > q
t p q
t -u p q
t -U 1 p q
t -U0 p q
t --unified=0 p q
t -c p q
t -C 0 p q
t -1u p q
t -u -U1 -2 p q
t -2 cut whole
t -y -W 40 --suppress-common-lines p q
t -y -W 30 x y
t --side-by-side --left-column -W 30 x y
t -u -L before -L after p q
t -u --label 'be fore' p q
t -q p q
t -s p p
t --brief --report-identical-files p p

echo "=== colour"
t --color=always x y
t -u --color=always x y
t --color=auto x y
t --color x x

echo "=== function lines"
printf 'int f()\n{\n  1\n  2\n  3\n  4\n  5\n  6\n}\n' > f1.c
sed 's/6/six/' f1.c > f2.c
t -up f1.c f2.c
t -u -F '^  [23]' f1.c f2.c

echo "=== binary files"
printf 'a\0b' > b1
printf 'a\0c' > b2
t b1 b2
t -q b1 b2
t -a b1 b2 | tr '\0' '@'
t b1 b1

echo "=== directories"
mkdir -p d1/sub d2 'd1/with space'
cp x d1/f
cp y d2/f
cp x d1/only
cp x d1/sub/q
cp x d1/skip.o
cp whole d2/second
t d1 d2
t -r d1 d2
t -rq d1 d2
t -rN -x '*.o' -x sub d1 d2
t -ru -x 'on*' --exclude skip.o d1 d2
cp -r d1 d3
t -rs d1 d3
t -rs d1 d1
printf 'sub\n*.o\nonly\nsecond\nwith space\n' > skip
t -rq -X skip d1 d2
t d1 y
t whole d2/f

echo "=== standard input"
diff - whole < cut
echo "status $?"
diff cut - < whole
echo "status $?"

diff -w <(echo 'a  b') <(echo 'a b')
echo "status $?"
diff <(printf 'a\nb\n') whole
echo "status $?"
diff <(echo a) <(echo b)
echo "status $?"
diff /dev/null empty
echo "status $?"

echo "=== errors"
t cut
t
t cut whole x
t --bogus cut whole
t -k cut whole
t missing cut
t -N missing cut
t -U x cut whole
t -u -c cut whole
t --color=sometimes cut whole
t -W 0 cut whole

echo "=== patch round trips"
round_trip() {
    diff "$@" "$from" "$to" > change
    cp "$from" copy
    patch -s copy change && cmp -s copy "$to" && echo "$from -> $to $* ok"
    patch -s -R copy change && cmp -s copy "$from" && echo "$to -> $from $* ok"
}
for pair in 'cut whole' 'whole cut' 'x y' 'y x' 'p q' 'cut y'; do
    set -- $pair
    from=$1 to=$2
    round_trip -u
    round_trip -U0
done

echo "=== many lines"
seq 1 60000 > many
sed -e '100s/$/ x/' -e '30000d' -e '59000a\
added' many > many2
t many many2
t -u0 many many2 | head -3
sed 's/$/ all different/' many | head -5000 > other
diff many other | wc -l
seq 60000 -1 40000 > reversed
diff many reversed > /dev/null
echo "status $?"
