#!/bin/bash
# zip and unzip: updating an archive without losing what it holds, option
# clusters, filters, directories, overwrite rules, damaged archives and
# exit statuses.

work=$(mktemp -d)
trap 'cd /; rm -rf "$work"' EXIT
cd "$work" || exit 1

t() {
    echo "\$ $*"
    "$@" 2>&1 < /dev/null
    echo "status $?"
}

names() {
    unzip -Z1 "$1"
}

leftovers() {
    ls -A | grep -E '^(zip|unzip)\.' || echo "no temporary files"
}

mkdir -p dir/sub dir/empty
echo hi > dir/f.txt
echo sub > dir/sub/s
echo one > f1
echo two > f2
seq 1 500 > big

touch -d '2024-01-02 03:04:06' dir/sub/s dir/f.txt dir/sub dir/empty dir

echo "=== an archive is updated, not replaced"
t zip a.zip f1
t zip a.zip f2
echo changed > f1
t zip a.zip f1 big
names a.zip
unzip -p a.zip f1

echo "=== option clusters, directories, filters"
t zip -rq9 tree.zip dir
names tree.zip
t zip -r filtered.zip . -x '*.zip' 'dir/sub/*' f2
t zip -r included.zip . -i '*.txt' f1
t zip -rD files.zip dir
t zip -rj flat.zip dir
t zip -j once.zip dir/f.txt dir/sub/../f.txt
t zip noext f1
printf 'f1\nf2\n' | zip -q listed.zip -@
names listed.zip
echo from stdin | zip -q - - | cat > piped.zip
unzip -p piped.zip
t zip -0 stored.zip big
t zip -v verbose.zip big
t zip ./dots.zip ./f1 dir//f.txt
names dots.zip

echo "=== freshen, update, delete, test, move"
touch -d '2020-01-01 12:00' f2
zip -q state.zip f2
t zip -u state.zip f2
t zip -f state.zip f2 f1
t zip -u state.zip f2 f1
touch -d '2030-01-01 12:00' f2
t zip -f state.zip f2 f1
t zip -T state.zip
t zip -d state.zip f1
t zip -d state.zip nope
t zip -d state.zip '*'
t unzip -l state.zip
echo gone > moved
t zip -m move.zip moved
ls moved 2> /dev/null || echo "moved is gone"

echo "=== mistakes leave the archive alone"
cp a.zip before.zip
t zip a.zip nope
t zip a.zip
t zip --bogus a.zip f1
t zip -K a.zip f1
t zip -e a.zip f1
mkdir other
echo other > other/f1
t zip -j a.zip f1 other/f1
t zip missing/dir.zip f1
cmp a.zip before.zip && echo unchanged
echo "not an archive" > junk.zip
t zip junk.zip f1
cat junk.zip
: > zero.zip
t zip zero.zip f1
wc -c < zero.zip
head -c 300 a.zip > cut.zip
cp cut.zip cut.before
t zip cut.zip f1
cmp cut.zip cut.before && echo unchanged
t zip partly.zip nope f1
names partly.zip
leftovers

echo "=== unzip: list, print, test"
t unzip -Z1 tree.zip
t unzip -p tree.zip dir/f.txt
t unzip -p tree.zip 'dir/s*'
t unzip -c tree.zip dir/f.txt
t unzip -t tree.zip
t unzip -tq tree.zip
t unzip -ql tree.zip nope
t unzip -qql tree.zip
t unzip -v tree.zip dir/f.txt

echo "=== unzip: existing files"
mkdir out
t unzip tree.zip -d out
echo mine > out/dir/f.txt
t unzip tree.zip -d out
cat out/dir/f.txt
t unzip -n tree.zip -d out
cat out/dir/f.txt
printf 'n\nN\n' | unzip -q tree.zip -d out 2>&1
echo "status $?"
cat out/dir/f.txt
printf 'x\ny\nn\n' | unzip -q tree.zip -d out 2>&1
echo "status $?"
cat out/dir/f.txt
echo mine > out/dir/f.txt
printf 'r\nout/renamed\nn\n' | unzip -q tree.zip -d out 2>&1
echo "status $?"
cat out/dir/f.txt out/renamed
t unzip -o tree.zip -d out
cat out/dir/f.txt
echo newer > out/dir/f.txt
touch -d '2035-01-01' out/dir/f.txt
rm out/dir/sub/s
t unzip -uo tree.zip -d out
cat out/dir/f.txt
rm out/dir/sub/s
t unzip -fo tree.zip -d out
ls out/dir/sub

echo "=== unzip: selection"
t unzip -d some tree.zip 'dir/s*'
t unzip tree.zip -x 'dir/sub/*' -d except
t unzip -j tree.zip -d junked
t unzip -C tree.zip 'DIR/F*' -d anycase
t unzip tree nope
t unzip -q tree.zip 'dir/f*' nope -d half
t unzip missing.zip
t unzip junk.zip
t unzip cut.zip
t unzip -Y tree.zip
t unzip

echo "=== damaged data never replaces a good file"
zip -q0 bad.zip dir/f.txt f1
printf 'H' | dd of=bad.zip bs=1 seek="$(grep -abo hi bad.zip | head -1 | cut -d: -f1)" conv=notrunc 2> /dev/null
mkdir keep
mkdir keep/dir
echo precious > keep/dir/f.txt
t unzip -t bad.zip
t unzip -o bad.zip -d keep
cat keep/dir/f.txt keep/f1
( cd keep/dir && leftovers )
cp bad.zip bad.before
t zip -T bad.zip f2
cmp bad.zip bad.before && echo unchanged

echo "=== other things in the way"
mkdir -p way1/f1 way2
echo file > way2/dir
t unzip -o a.zip f1 -d way1
t unzip tree.zip dir/f.txt -d way2
cat way2/dir
unzip -p a.zip big | head -n 1
mkdir -p loop/in
ln -s "$work/loop" loop/in/back 2> /dev/null
zip -r loop.zip loop 2>&1 | grep -v back

echo "=== names and times"
echo x > 'žluť.txt'
echo x > 'two words'
touch -d '2024-01-02 03:04:05' 'žluť.txt'
zip -q names.zip 'žluť.txt' 'two words'
names names.zip
mkdir named
unzip -q names.zip -d named
ls named
date -r 'named/žluť.txt' '+%F %T'
t unzip -l names.zip 'ž*'

echo "=== an archive with a program in front"
{ printf 'PROGRAM.'; cat tree.zip; } > sfx.zip
t unzip -tq sfx.zip
t zip -q sfx.zip f1
head -c 8 sfx.zip
echo
t unzip -tq sfx.zip
names sfx.zip | tail -1
