#!/bin/bash
# In a repository seen before, the prompt does not wait for `git status`: it
# shows the last known state and is drawn again when a new one arrives (#319).

if [ -x ../../x64/Release/wbsh.exe ]; then
	W=$PWD/../../x64/Release/wbsh.exe
else
	W=$PWD/../../x64/Debug/wbsh.exe
fi

D=$(mktemp -d) || exit 1
mkdir "$D/home" "$D/repo"
cd "$D/repo" || exit 1

g() {
	git -c user.name=t -c user.email=t@example.com -c core.autocrlf=false "$@" > /dev/null 2>&1
}

g init -q .
g symbolic-ref HEAD refs/heads/main
echo one > a.txt
g add a.txt
g commit -q -m first

# Every status runs the clean filter on the touched file, for a second.
printf '[filter "slow"]\n\tclean = "sleep 1; cat"\n' > "$D/home/.gitconfig"
echo '*.txt filter=slow' > .git/info/attributes
touch -d '2001-02-03 04:05:06' a.txt

# A line in the log when the shell starts on a prompt and one when it is built.
export HOME=$D/home INPUTRC=/dev/null WBSH_GIT_STATUS_WAIT=5000
export PROMPT_COMMAND='echo "start ${EPOCHREALTIME/./}" >> ../log'
export PS1='\g$(echo "built ${EPOCHREALTIME/./}" >> ../log)> '
unset GIT_CONFIG_GLOBAL WBSH_GIT_NO_DIRTY

{
	sleep 5
	printf ':\r'
	sleep 3
	printf 'echo two > a.txt\r'
	sleep 4
	printf 'exit\r'
	sleep 1
} | timeout 60 unbuffer -p "$W" --norc > ../screen

cd "$D" || exit 1
echo "=== prompts that waited for a git status of a second"
awk '
	$1 == "start" { start = $2; prompt++; next }
	start != ""   { print "prompt " prompt ": " ($2 - start < 900000 ? "at once" : "waited"); start = "" }
' log

echo "=== the new state is drawn when it arrives"
sed $'s/\e\\[[0-9;?]*[A-Za-z]//g' screen | grep -o '(main[^)]*)' | uniq

cd /
rm -rf "$D"
