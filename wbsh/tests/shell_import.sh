#!/bin/bash
# `wbsh-import`: aliases and exports of ~/.bashrc go to ~/.wbshrc, the
# history of bash and PowerShell in front of wbsh's own; and the line the
# first interactive start shows.

WBSH=../../x64/Release/wbsh.exe
[ -x "$WBSH" ] || WBSH=../../x64/Debug/wbsh.exe
D=$(mktemp -d) || exit 1
D=$(cd "$D" && pwd)

run() {
    env -u WBSH_INIT_COMMAND -u HISTSIZE -u HISTFILESIZE -u HISTTIMEFORMAT HOME="$D" \
        HISTFILE="$D/.wbsh_history" APPDATA="$(cygpath -w "$D/roaming")" "$WBSH" -c "$1"
}

echo "=== nothing to bring over"
run __importhint
run wbsh-import

cat > "$D/.bashrc" <<'EOF2'
# my settings
alias ll='ls -l' la='ls -A'
export EDITOR=vim
export PATH="$HOME/bin:$PATH"
export PATH="$HOME/tools:$PATH"
export SHELL_ONLY
alias
alias -p > /dev/null
PLAIN=1
if [ -n "$PS1" ]; then
    alias inside=no
fi
helper() { alias function=no; }
alias gs='git status'   # a comment
export GREETING='two
lines'
EOF2
printf "alias extra='echo extra'\n" > "$D/.bash_aliases"
echo "=== the first start tells what there is"
run __importhint
printf '#1700000000\ngit status\n#1700000001\nmake\n' > "$D/.bash_history"
run __importhint
mkdir -p "$D/roaming/Microsoft/Windows/PowerShell/PSReadLine"
printf 'Get-Date\r\nmake\r\nGet-Item `\r\nx\r\nGet-Date\r\n' \
    > "$D/roaming/Microsoft/Windows/PowerShell/PSReadLine/ConsoleHost_history.txt"
run __importhint

echo "=== -n only shows it"
run 'wbsh-import -n'
ls -A "$D"

echo "=== the settings, for this shell and the next one"
printf 'alias gs="mine"' > "$D/.wbshrc"
run 'wbsh-import settings; alias ll; echo "$EDITOR"'
cat "$D/.wbshrc"
run __importhint

echo "=== the history, older than wbsh's own"
printf '#!wbsh-history-v3\n#1800000000\n0\tmake\n1\tfalse\n' > "$D/.wbsh_history"
run 'wbsh-import history; history'
cat "$D/.wbsh_history"

echo "=== a second run finds nothing new"
run wbsh-import

echo "=== the history limit drops imported commands first"
printf '#!wbsh-history-v3\n0\tlast\n' > "$D/.wbsh_history"
run 'HISTSIZE=2; wbsh-import history; history'

echo "=== bad usage"
run 'wbsh-import everything'; echo "status $?"
rm -rf "$D"
