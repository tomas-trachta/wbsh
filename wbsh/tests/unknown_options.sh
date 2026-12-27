#!/bin/bash
# Every built-in command refuses an option it does not know (#313). Skipping
# it gave a wrong answer with status 0. The output lists the exceptions, each
# with its reason below, and the few commands that are not run at all.

WBSH=$(cd ../../x64/Release 2>/dev/null && pwd)/wbsh.exe
[ -x "$WBSH" ] || WBSH=$(cd ../../x64/Debug && pwd)/wbsh.exe

# A copy without wbshsdk.dll beside it loads no utils, whose commands would
# otherwise be listed as built in.
rm -rf _run_tmp/unknown_options _run_tmp/unknown_options_bin
mkdir -p _run_tmp/unknown_options _run_tmp/unknown_options_bin
cp "$WBSH" _run_tmp/unknown_options_bin/wbsh.exe
WBSH=$PWD/_run_tmp/unknown_options_bin/wbsh.exe
cd _run_tmp/unknown_options || exit 1

# Accepted as in bash and GNU:
#   : [ echo expr let test true          any word is data to them
#   break continue                       nothing to break out of is no failure
#   false                                fails, and has nothing to say

# Run programs or open windows.
not_run='^(start|sudo|su|winpty|fzf)$'

# Names that start with __ are hooks for the tests.
builtins=$("$WBSH" --norc -c 'enable -a' | while read -r _ name; do
	[[ $name == __* ]] || echo "$name"
done | sort -u)

twice='"$1" --bogus-option; echo $? >&3; "$1" --bogus-option f f; echo $? >&3'

for name in $builtins; do
	if [[ $name =~ $not_run ]]; then
		echo "not run: $name"
		continue
	fi

	printf 'x\n' > f
	timeout 20 "$WBSH" --norc -c "$twice" sweep "$name" > out 2> err 3> status < /dev/null
	ended=$?
	statuses=$(tr '\n' ' ' < status)

	if [ $ended -eq 124 ]; then
		echo "does not end: $name"
	elif [[ " $statuses" == *" 0 "* ]]; then
		echo "accepts it: $name ($statuses)"
	elif ! [ -s err ] && [ "$name" != false ]; then
		echo "says nothing: $name ($statuses)"
	fi

	[ "$(cat f)" = x ] || echo "$name changed f"
	for left in *; do
		case $left in f|out|err|status) ;; *) echo "$name left $left"; rm -rf -- "$left" ;; esac
	done
done

cd ../.. && rm -rf _run_tmp/unknown_options _run_tmp/unknown_options_bin
