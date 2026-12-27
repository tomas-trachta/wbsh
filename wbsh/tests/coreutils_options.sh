#!/bin/bash
# The options #313 found missing or ignored: du, realpath, readlink,
# basename, dirname, seq, base64, cmp, tac, ln, mkdir, rmdir and the small
# commands that answer who and where. Checked against GNU coreutils 9.4.

work=$(mktemp -d)
trap 'cd /; rm -rf "$work"' EXIT
cd "$work" || exit 1
root=$(realpath .)

# Shows NUL as | and hides the temporary directory.
t() {
	echo "\$ $*"
	"$@" 2>&1 < /dev/null | tr '\0' '|' | sed "s#$root#ROOT#g"
	echo "status ${PIPESTATUS[0]}"
}

mkdir -p dir/sub/deep
printf 'hello\nworld\nlast' > dir/f.txt
printf 'hellO\nworld\nlast+' > dir/g
head -c 3000 /dev/zero > dir/sub/g.txt
head -c 100 /dev/zero > dir/sub/deep/h
head -c 2500000 /dev/zero > big

echo "=== du"
t du -b dir
t du -ab dir
t du -sb dir
t du -b --max-depth=1 dir
t du -b -d0 dir
t du -bS dir
t du -bc dir/f.txt dir/sub/g.txt
t du -b0s dir
t du -b dir/sub dir
t du -b dir dir
t du -b --exclude=sub dir
t du -b --exclude='*.txt' dir
t du -b -t 3000 dir
t du --apparent-size dir
t du -h --apparent-size big dir/sub/g.txt
t du --si --apparent-size big
t du -BM --apparent-size big
t du -B 1000 --apparent-size big
t du -m --apparent-size big
t du -sh big
t du -s -a dir
t du -s --max-depth=1 dir
t du --max-depth=x dir
t du nope
ln dir/f.txt dir/hard
t du -b dir
t du -bl dir
rm dir/hard

echo "=== realpath"
t realpath --relative-to=dir dir/sub/g.txt
t realpath --relative-to=dir .
t realpath --relative-to=dir dir
t realpath --relative-to dir/sub dir/f.txt
t realpath --relative-base=dir dir/f.txt big
t realpath --relative-to=dir --relative-base=. dir/f.txt /c/Windows
t realpath --relative-to=dir/sub --relative-base=dir/sub/deep dir/f.txt
t realpath --relative-to=nope dir
t realpath nope
t realpath nope/x
t realpath -m nope/x/../y
t realpath -e nope
t realpath -q nope/x
t realpath -z dir big
t realpath dir/f.txt/
t realpath ''
t realpath

echo "=== readlink"
t readlink dir
t readlink -v dir
t readlink -e nope
t readlink -ev nope
t readlink -f dir/sub/../f.txt
t readlink -fn dir
t readlink -f nope/x
t readlink -m nope/x
t readlink

echo "=== basename and dirname"
t basename -a a/b c/d
t basename -s .txt a/b.txt c.txt
t basename --suffix=.c x.c
t basename -az a/b c
t basename a/b.txt .txt
t basename .txt .txt
t basename a b c
t basename /
t basename a//
t basename -- -a
t basename
t dirname a/b c d/e/f / a//b a/b// //a ''
t dirname -z a/b c
t dirname

echo "=== seq"
t seq 0
t seq 3 1
t seq -w 8 11
t seq -w -5 5 5
t seq -w 0.5 0.25 1.5
t seq -w 1 4.5 10
t seq 1 .1 1.5
t seq 0 0.1 0.3
t seq 1.5 3
t seq 0 0.10 0.2
t seq -3 -1
t seq 5 -2 1
t seq 9007199254740993 9007199254740994
t seq 1e2 101
t seq 0x10 0x11
t seq -f %03g 2
t seq -f '%% %.2f!' 1 0.5 2
t seq -s , 3
t seq -s: 3
t seq --separator=- 3
t seq -f x 3
t seq -f %d 3
t seq -f %g%g 3
t seq -w -f %g 3
t seq 1 0 2
t seq a
t seq 1 2 3 4
t seq
t seq -x 3

echo "=== base64 and base32"
echo 'aGk=' | base64 -di; echo "status $?"
echo '!!aG k=' | base64 -di; echo "status $?"
echo '!!aGk=' | base64 -d; echo "status $?"
printf 'hello, world' | base64 -w5
printf 'hello, world' | base64 -w0; echo
printf 'hello, world' | base64 --wrap=0 | base64 --decode; echo
printf 'hello, world' | base32 -w0; echo
echo 'NBUQ!====' | base32 -di; echo "status $?"
t base64 -w x dir/f.txt
t base64 dir/f.txt dir/g
t base64 nope

echo "=== cmp"
t cmp dir/f.txt dir/g
t cmp -b dir/f.txt dir/g
t cmp -l dir/f.txt dir/g
t cmp -bl dir/f.txt dir/g
t cmp -s dir/f.txt dir/g
t cmp -n 4 dir/f.txt dir/g
t cmp -i 5 dir/f.txt dir/g
t cmp -i 5:4 dir/f.txt dir/g
t cmp dir/f.txt dir/g 5 5
t cmp dir/f.txt
t cmp -i x dir/g dir/g
t cmp -s -l dir/g dir/g
t cmp nope dir/g
t cmp dir dir/g
t cmp
cat dir/g | cmp dir/g -; echo "status $?"
cp big big2; printf x >> big2
t cmp big big2

echo "=== tac"
t tac dir/f.txt; echo
t tac -b dir/f.txt; echo
t tac -s o dir/f.txt; echo
t tac nope

echo "=== mkdir and rmdir"
t mkdir -v m1
t mkdir -pv m1/a/b
t mkdir -p m1/a/b
t mkdir m1
t rmdir m1
t rmdir --ignore-fail-on-non-empty m1
t rmdir -pv m1/a/b
t rmdir big
t rmdir nope
ls big

echo "=== ln"
t ln dir/f.txt h1
t ln dir/f.txt h1
t ln -f dir/g h1
cmp h1 dir/g && echo replaced
t ln -f h1 h1
t ln -v dir/f.txt h2
t ln h1 h2 dir/sub
ls dir/sub
t ln -t dir/sub/deep h1
ls dir/sub/deep
t ln dir d2
t ln nope x
t ln h1 h2 nodir
t ln -T h1
t ln -r h1 x
t ln

echo "=== truncate"
t truncate -s 5 --bogus dir/f.txt
t truncate -c -s 5 dir/f.txt
cat dir/f.txt; echo
t truncate -r dir/f.txt h1
wc -c < h1
t truncate h1
t truncate -s x h1

echo "=== who and where"
[ "$(id -un)" = "$(whoami)" ] && [ "$(logname)" = "$(whoami)" ] && echo "same name"
t id -u
t id -zu; echo
t id -G
t id -n
t id -ug
t id no-such-user
t groups no-such-user
t whoami x
t uname -x
t uname x
t nproc x
t nproc --ignore=100000
t nproc --ignore=x
[ "$(nproc --all)" -ge 1 ] && echo "nproc --all"
t uuidgen --time
t uptime -x
uptime -s | grep -cE '^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9:]{8}$'
free -t | awk '{ print $1, NF }'
t free -x
t pwd -x
t times -x

echo "=== awk"
t awk --bogus '{ print }' dir/f.txt
t awk -x '{ print }' dir/f.txt
t awk -F
t awk -F: -v a=1 -- 'BEGIN { print a, ARGC, ARGV[1], ARGV[2] }' -x --bogus
echo 'BEGIN { print ARGV[1] }' > prog.awk
t awk -f prog.awk -v
t awk -vb=2 -F, 'BEGIN { print b FS }'
t awk --assign b=3 -e 'BEGIN { print b }'

echo "=== --version"
for name in ls du realpath sort grep awk yes watch; do
	"$name" --version | sed 's/[0-9.]*$/X/'
done
