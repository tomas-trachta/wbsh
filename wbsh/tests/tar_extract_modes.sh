# tar x: the modes and times of new files, and of files that replace others.
d=$(mktemp -d)
cd "$d"

mkdir src
printf '#!/bin/sh\necho hi\n' > src/script
printf '#!/bin/sh\necho hi\n' > src/plain_script
printf 'data\n' > src/data
printf 'data\n' > src/tool
printf 'x' > src/one_byte
: > src/empty
printf 'locked\n' > src/locked
chmod 755 src/script src/tool
chmod 644 src/plain_script src/data
chmod 444 src/locked
touch -d '2020-02-03 04:05:06' src/*
tar czf src.tgz src

show() {
    stat -c '%a %n' "$1"/*
    for f in "$1"/*; do
        [ "$(stat -c %Y "$f")" = "$(stat -c %Y "src/${f##*/}")" ] || echo "$f has another time"
    done
}

echo "== new files"
mkdir new
tar xzf src.tgz -C new
show new/src
cat new/src/data new/src/one_byte new/src/locked
echo

echo "== over files with other modes"
chmod 755 new/src/data
chmod 644 new/src/script new/src/tool
touch new/src/*
tar xzf src.tgz -C new
show new/src

echo "== without times"
mkdir now
tar xzmf src.tgz -C now
[ now/src/data -nt src/data ] && echo "data keeps the time it was written"
stat -c '%a %n' now/src/tool now/src/locked

echo "== kept"
echo mine > now/src/data
tar xzkf src.tgz -C now src/data
echo "status $?"
cat now/src/data

chmod -R u+w "$d"
cd /
rm -rf "$d"
