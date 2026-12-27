#!/bin/bash
# A paste at the prompt of a real console: it arrives whole and in order,
# with characters of two UTF-16 units, however many lines it has, and what
# comes behind it is the next command.

if [ -x ../../x64/Release/wbsh.exe ]; then
	W=$PWD/../../x64/Release/wbsh.exe
else
	W=$PWD/../../x64/Debug/wbsh.exe
fi

T=_console_paste_tmp
rm -rf $T
mkdir -p $T/home
cd $T || exit 1
export HOME=$PWD/home

count=1500

pasted() {
	printf 'cat > pasted.txt <<X\n'
	for ((i = 0; i < count; ++i)); do
		printf 'line %d: 😀 žluť 日本 👍\n' "$i"
	done

	printf 'X\n'
}

{
	sleep 2
	pasted | tr '\n' '\r'
	sleep 1
	printf '\r'
	sleep 1
	printf 'echo "behind the paste 😀" > behind.txt\r'
	sleep 1
	printf 'exit\r'
	sleep 1
} | timeout 60 unbuffer -p "$W" --norc > /dev/null

echo "=== every line, in order"
pasted | sed -e 1d -e '$d' | cmp - pasted.txt && echo "$count lines as pasted"
sed -n '1p;$p' pasted.txt
echo "=== the next command"
cat behind.txt

cd .. || exit 1
rm -rf $T
