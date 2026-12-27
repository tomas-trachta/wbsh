#!/bin/bash
# Ctrl+C ends a built-in command, whatever it is busy with: status 130, no
# half result, nothing after it runs, no file lost (#314). `__ctrlc MS`
# presses it through the test hook.

if [ -x ../../x64/Release/wbsh.exe ]; then
	W=$PWD/../../x64/Release/wbsh.exe
else
	W=$PWD/../../x64/Debug/wbsh.exe
fi

D=$(mktemp -d) || exit 1
cd "$D" || exit 1

pressed() {
	timeout 30 "$W" -r -O globstar -c "__ctrlc ${2:-300}; $1; echo not reached" 2>&1
	echo "$1: $?"
}

echo "=== endless output"
pressed 'yes > /dev/null'
pressed 'seq 1000000000 > /dev/null'

echo "=== endless input, no half result"
for command in wc 'grep -c x' sort uniq 'awk "{ n++ } END { print n }"' 'tail -n 1' md5sum \
	'xargs echo' nl 'sed -n \$=' tac 'cmp - /dev/zero'; do
	pressed "$command < /dev/zero"
done
for command in cat 'tr a b' 'head -n 1000000000' 'cut -c 1' 'od -An' base64 gzip; do
	pressed "$command < /dev/zero > /dev/null"
done

echo "=== only computing"
pressed 'awk "BEGIN { while (1) n++ }"'
pressed 'awk "BEGIN { for (;;) ; } END { print 1 }"'
echo 'while (1) x = x + 1' > loop.bc
pressed 'sed ":a; ba" loop.bc'
pressed 'bc loop.bc'

echo "=== waiting for a job"
pressed 'sleep 20 & wait'
pressed 'sleep 20 & wait $!'
pressed 'sleep 20 & wait -n'
pressed 'tail -f /dev/null'

echo "=== in a condition"
for command in 'while yes > /dev/null; do :; done' 'until yes > /dev/null; do :; done' \
	'if yes > /dev/null; then echo bad; fi' 'if yes > /dev/null; then :; else echo bad; fi'; do
	timeout 30 "$W" -r -c "__ctrlc 300; $command" 2>&1
	echo "$command: $?"
done

echo "=== directory trees"
mkdir -p tree/{a,b,c,d,e,f,g,h}/{1,2,3,4,5,6,7,8}/{x,y,z}
for directory in tree/*/*/*; do echo text > $directory/file; done
for command in 'grep -r text tree' 'find tree' 'du -s tree' 'ls -R tree' 'cp -r tree copy' \
	'chmod -R u+w tree' 'tar cf tree.tar tree' 'echo tree/**/*'; do
	pressed "while $command > /dev/null; do :; done" 700
done

echo "=== nothing is changed on half a result"
echo kept > file
kept() {
	pressed "$1" "$2"
	cat file
}
kept 'grep x /dev/zero || rm file'
kept '! grep x /dev/zero && rm file'
kept 'rm file $(yes nothing)'
kept 'sort -o file file /dev/zero'
kept 'sed -i ":a; s/kept/kept/; ba" file'
kept 'yes | xargs -n 1 true; rm file'
kept 'find file ! -exec sleep 9 \; -delete' 1000
head -c 40000000 /dev/urandom > big
pressed 'xz big' 500
ls big*

echo "=== the key pressed on a pseudoconsole"
export HOME=$D PS1='$ ' INPUTRC=/dev/null
{
	sleep 3
	for command in 'yes > /dev/null' 'grep x /dev/zero' 'yes | cat > /dev/null' 'sleep 60 & wait'; do
		printf '%s\r' "$command"
		sleep 2
		printf '\003'
		sleep 2
		printf 'echo "$?" >> statuses\r'
		sleep 1
	done
	printf 'exit\r'
	sleep 1
	printf 'exit\r'
	sleep 1
} | timeout 60 unbuffer -p "$W" --norc > /dev/null
cat statuses

cd /
rm -rf "$D"
