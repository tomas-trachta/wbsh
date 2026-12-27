#!/bin/bash
# What the shell says at the prompt after a common mistake: the command
# that was probably meant, how to write a path that lost its backslashes;
# `shopt -s cdspell` and `autocd`; and that a script gets none of this.

WBSH=../../x64/Release/wbsh.exe
[ -x "$WBSH" ] || WBSH=../../x64/Debug/wbsh.exe
WBSH=$(cd "${WBSH%/*}" && pwd)/${WBSH##*/}
D=$(mktemp -d) || exit 1
D=$(cd "$D" && pwd)
cd "$D"
mkdir -p "projects/first one" projects/second bin
printf '#!/bin/bash\necho real\n' > bin/zebracommand

session() {
    env -u WBSH_INIT_COMMAND HOME="$D" HISTFILE= PS1='$ ' PS2='> ' PATH="$D/bin" \
        "$WBSH" -i 2>&1 | grep -v '^[$>] \|^wbsh .*type `exit`' | sed "s|$D|<dir>|g"
}

echo "=== the command that was probably meant"
session <<'EOF2'
gerp x
sl
zerbacommand
zebracomand
qqqqqq
./gerp
alias deploy=:
deplyo
f() { gerp x; }
f
(gerp x)
gerp x | :
EOF2

echo "=== a handler takes the place of the hint"
session <<'EOF2'
command_not_found_handle() { echo "handled $1"; return 127; }
gerp x
EOF2

echo "=== an unquoted Windows path"
session <<'EOF2'
cd C:\no\such\dir
cat C:\no\such\Program\ Files\x
cd C:\no\such\dir 2> /dev/null
cd 'C:\no\such\dir'
echo C:\no\such\dir
EOF2

echo "=== cdspell"
session <<'EOF2'
cd porjects
shopt -s cdspell
cd porjects
pwd
cd "frist one"
pwd
cd ../secnd
pwd
cd ../nothing
EOF2

echo "=== autocd"
session <<'EOF2'
projects
./projects
shopt -s autocd
projects
pwd
"first one"
pwd
..
pwd
second extra
EOF2

echo "=== a script gets none of this"
cat > script <<'EOF2'
shopt -s cdspell autocd
gerp x
cd C:\no\such\dir
cd porjects
./projects
EOF2
"$WBSH" script 2>&1 | sed "s|$D|<dir>|g"
cd /
rm -rf "$D"
