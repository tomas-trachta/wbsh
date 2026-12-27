#!/bin/bash
# The registry's PATH directories that the caller's PATH lacks go behind it:
# a virtualenv's own pip has to win over the installed one (#315).

if [ -x ../../x64/Release/wbsh.exe ]; then
	WBSH=$PWD/../../x64/Release/wbsh.exe
else
	WBSH=$PWD/../../x64/Debug/wbsh.exe
fi

mkdir -p _run_tmp
D=$PWD/_run_tmp/path_order
rm -rf "$D"
mkdir -p "$D/mine"
printf '#!/bin/sh\necho "my certutil"\n' > "$D/mine/certutil"
printf '#!/bin/sh\necho "my git"\n' > "$D/mine/git"
SYSTEM=$(cygpath -u "$SYSTEMROOT")/System32

count_of() {
	tr : '\n' | sed 's,/*$,,' | grep -icx "$1"
}

echo "=== the caller's directories stay first"
PATH=$D/mine "$WBSH" -c 'certutil; git'
first=$(PATH=$D/mine "$WBSH" -c 'echo "${PATH%%:*}"')
[ "$first" = "$D/mine" ] && echo "still in front" || echo "in front: $first"

echo "=== the missing ones are still added"
PATH=$D/mine "$WBSH" -c 'type -P whoami > /dev/null && echo "whoami found"'

echo "=== case and a trailing slash do not make a directory missing"
upper=$(echo "$SYSTEM" | tr a-z A-Z)
PATH=$upper/ "$WBSH" -c 'echo "$PATH"' | count_of "$SYSTEM"

echo "=== a longer directory does not hide its parent"
PATH=$SYSTEM/Wbem "$WBSH" -c 'echo "$PATH"' | count_of "$SYSTEM"

echo "=== System32's bash, find and sort stay behind Git's"
PATH=$SYSTEM "$WBSH" -c '
	for name in bash find sort; do
		first=$(type -aP $name | head -n 1)
		case $first in
		*/[Ss]ystem32/*) echo "$name is $first" ;;
		*) echo "$name ok" ;;
		esac
	done'

rm -rf "$D"
