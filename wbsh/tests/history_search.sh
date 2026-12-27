#!/bin/bash
# History at the prompt: the list Ctrl-R shows below the line, searches that
# ignore case, Up and Down by prefix, a prediction taken word by word, and
# the time, directory and duration each entry keeps in the history file.

WBSH=../../x64/Release/wbsh.exe
[ -x "$WBSH" ] || WBSH=../../x64/Debug/wbsh.exe
D=$(mktemp -d) || exit 1
D=$(cd "$D" && pwd)
WBSH=$(cd "${WBSH%/*}" && pwd)/${WBSH##*/}
HOME=$D
cd "$D"

history -c
history -s 'git commit -m first'
history -s 'echo Hello World'
history -s 'git status'
history -s 'ls -la'
history -s 'git status'
history -s 'make test'

echo "=== the search ignores case until the query has a capital"
__lineedit '<C-r>' 'hello' '<ESC>'
__lineedit '<C-r>' 'Hello' '<ESC>'
__lineedit 'typed' '<C-r>' 'HELLO' '<C-g>'
bind 'set history-list off'
__lineedit '<C-r>' 'hello world' '<ESC>'
__lineedit '<C-r>' 'HELLO' '<ESC>'
bind 'set history-list on'

echo "=== the list: matches in the line and below it, each command once"
__lineedit -o -c 60 -l 12 -p '$ ' '<C-r>' 'g' '<ESC>'

echo "=== fuzzy matches come after the ones that hold the query"
__lineedit '<C-r>' 'gcm' '<ESC>'
__lineedit '<C-r>' 'st' '<ESC>'
__lineedit '<C-r>' 'zq' '<ESC>'

echo "=== keys choose in the list, and other keys go on from the match"
__lineedit '<C-r>' 'git' '<DOWN>' '<ESC>'
__lineedit '<C-r>' 'git' '<C-r>' '<ESC>'
__lineedit '<C-r>' 'git' '<DOWN>' '<UP>' '<ESC>'
__lineedit '<C-r>' '<DOWN>' '<DOWN>' '<ESC>'
__lineedit '<C-r>' '<PGDN>' '<ESC>'
__lineedit '<C-r>' 'git' '<DOWN>' '<ENTER>'
__lineedit '<C-r>' 'git' '<DOWN>' '<END>' '!'
__lineedit 'typed' '<C-r>' 'git' '<DOWN>' '<C-g>'

echo "=== Up and Down walk the entries that start with the typed text"
__lineedit 'git' '<UP>'
__lineedit 'git' '<UP>' '<UP>'
__lineedit 'git' '<UP>' '<UP>' '<DOWN>'
__lineedit 'git' '<UP>' '<DOWN>'
__lineedit 'nothing' '<UP>'
__lineedit '<UP>' '<UP>'
__lineedit 'git' '<C-p>'

echo "=== a prediction is taken word by word"
__lineedit 'git c' '<C-RIGHT>'
__lineedit 'git c' '<C-RIGHT>' '<C-RIGHT>'
__lineedit 'git c' '<M-f>' 'x'
__lineedit 'git c' '<RIGHT>'

session() {
    env -u WBSH_INIT_COMMAND -u HISTSIZE -u HISTFILESIZE -u HISTCONTROL -u HISTTIMEFORMAT \
        HISTFILE="$D/hist" HISTIGNORE='__*' PS1='$ ' PS2='> ' \
        "$WBSH" -i 2>&1 | grep -v '^[$>] '
}

masked() {
    sed -e 's/^#[0-9]\{9,\}$/#<seconds>/' -e 's/^#@[0-9]*/#@<ms>/' -e "s|$D|<dir>|" "$D/hist"
}

echo "=== the file keeps the time, the duration and the directory"
mkdir "$D/sub dir"
session <<EOF2 > /dev/null
cd "$D/sub dir"
false
EOF2
masked

echo "=== the list can show what ran in this directory only"
cat > "$D/hist" <<EOF2
#!wbsh-history-v3
#@1500	$D/sub dir
0	echo here
#@75000	$D
3	echo there
0	echo unknown
EOF2
session <<'EOF2'
cd 'sub dir'
__lineedit '<C-r>' 'echo' '<DOWN>' '<ESC>'
__lineedit '<C-r>' '<C-d>' 'there' '<C-g>'
__lineedit '<C-r>' '<C-d>' 'echo' '<ESC>'
__lineedit '<C-r>' '<C-d>' '<C-d>' 'there' '<ESC>'
__lineedit -o -c 70 -l 9 '<C-r>' 'echo' '<DOWN>' '<DOWN>' '<C-d>' '<C-g>'
EOF2
cd /
rm -rf "$D"
