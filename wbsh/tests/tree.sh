# tree: the listing, its filters, .gitignore rules, sorting and JSON.
d=$(mktemp -d)
cd "$d"

mkdir -p src/deep .hidden empty project/build/out project/lib/sub
echo 12345 > src/main.c
head -c 5000 /dev/zero > src/deep/data
echo hi > 'two words'
echo > f10
echo > f9
echo > project/lib/a.o
echo > project/lib/keep.o
echo > project/lib/sub/b.o
echo > project/lib/sub/note.txt
echo > project/build/out/result
printf '*.o\n!keep.o\n/build/\n' > project/.gitignore
touch -d '2020-01-02 03:04:05' src/main.c f9 src
touch -d '2021-01-02 03:04:05' f10
touch -d '2022-01-02 03:04:05' 'two words'

show() {
    echo "== tree $*"
    tree "$@"
    echo "status $?"
}

show
show -a -L 1
show -d
show -P '*.o'
show -P '*.o' --prune
show -I 'project|e*'
show --gitignore project
show -a --gitignore project
show -L 1 --dirsfirst
show -L 1 -v
show -L 1 -r
show -L 1 --sort=mtime -I 'empty|project|src'
show -s src/deep
show -h src/deep
show -D --timefmt %F src -I deep
show -if src
show -F -L 1
show -Q -L 1 --noreport
show --charset=ascii src
show -J src project/build
show -o listing src
cat listing
show f9
show nowhere
show -L 0
show --bogus
show --filelimit 2 -L 1

cd /
rm -rf "$d"
