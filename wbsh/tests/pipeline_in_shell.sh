#!/bin/bash
# Pipelines of carried filters run inside the shell, on threads (#349):
# what a script sees must not differ from stages that are processes.

if [ -x ../../x64/Release/wbsh.exe ]; then
    W=$PWD/../../x64/Release/wbsh.exe
else
    W=$PWD/../../x64/Debug/wbsh.exe
fi

D=$(mktemp -d) || exit 1
cd "$D" || exit 1
printf 'pear 3\napple 1\nfig 2\napple 9\n' > fruit

echo "=== chains"
cat fruit | sort | uniq | head -2
echo "one two three" | tr ' ' '\n' | sort -r | paste -sd, -
seq 100000 | grep 7 | wc -l
printf '%s\n' c a b | sort | nl -ba | tail -1
x=$(echo "a:b:c" | cut -d: -f2 | tr a-z A-Z); echo "[$x]"
awk '{ print $2, $1 }' fruit | sort -n | sed 's/ /=/;1d'

echo "=== status"
echo x | grep y | cat; echo "$? ${PIPESTATUS[*]}"
false | grep y | wc -l; echo "${PIPESTATUS[*]}"
set -o pipefail
echo x | grep y | cat; echo "pipefail $?"
yes | head -1 > /dev/null; echo "yes $? ${PIPESTATUS[*]}"
seq 1000000 | head -2 | tail -1; echo "${PIPESTATUS[*]}"
set +o pipefail
! echo x | grep -q x; echo "negated $?"
(set -e; echo x | grep y | cat; echo "still here"; echo x | cat | grep y; echo "not here")
echo "errexit $?"

echo "=== redirections of a stage"
sort < fruit | head -1
cat fruit missing 2> err | wc -l; grep -c missing err
cat missing 2>&1 | grep -c 'No such file'
cat missing |& tr -d '\n' | grep -c missing
sort fruit | head -1 > out; cat out
echo a | cat >> out; tail -1 out
(cat fruit | sort > nosuchdir/x | cat; echo "${PIPESTATUS[@]:1}") 2>&1 | sed "s/^.*line [0-9]*: //"
{ echo first | cat; echo second | cat; } > both; cat both

echo "=== beside shell code"
for i in 3 1 2; do echo "$i"; done | sort | tr '\n' ' '; echo
{ cd /; exec 3> /dev/null; echo inside; } | cat | sed 's/$/ out/'
pwd | grep -c "$(basename "$D")"
f() { echo "f $1"; }; f x | tr a-z A-Z
f x | cat fruit | wc -l
while read -r name count; do echo "$name" | tr a-z A-Z | cut -c1-2; done < fruit | paste -sd' ' -
printf '1\n2\n3\n' > lines
{ read -r a; head -1 | cat; } < lines; echo "a=$a"

echo "=== words"
v=fig; echo "$v" | grep "$v"
echo "$(echo nested | rev)" | rev
unset n; echo x | cat "${n:=fruit}" | wc -l; echo "[$n]"
i=1; echo x | head -$((i++)) | cat; echo "i=$i"
(echo x | cat ${undefined?gone} | wc -l; echo "${PIPESTATUS[@]:1}") 2>&1 | sed "s/^.*line [0-9]*: //" | sort
printf 'b\nA\na\nB\n' | LC_ALL=C sort | paste -sd, -
echo '{"a":[1,2]}' | jq -c '.a' | sed 's/,/;/'

echo "=== shadowed"
cut() { echo "my cut"; }
echo a:b | cut -d: -f1 | cat
unset -f cut
echo a:b | cut -d: -f1 | cat
(set -x; echo t | cat) 2>&1 | sort
trap 'echo "debug: $BASH_COMMAND"' DEBUG
echo d | cat
trap - DEBUG

echo "=== lastpipe"
shopt -s lastpipe
echo "in here" | cat | read -r got; echo "[$got]"
shopt -u lastpipe

echo "=== a long run"
total=0
for n in {1..300}; do
    r=$(echo "$n" | sed 's/$/0/' | cut -c1-9)
    total=$((total + r))
done
echo "$total"

echo "=== descriptors and directories of a stage beside them"
for i in {1..50}; do
    { exec 3> f3 4> f4; echo "$i" >&3; echo "$i"; exec 3>&- 4>&-; } | cat | sed 's/^/n/' | grep -qx "n$i" || echo "lost $i"
    [ "$(cat f3)" = "$i" ] || echo "f3 $i"
done

echo "=== Ctrl+C"
for command in 'yes | cat > /dev/null' 'cat /dev/zero | sort | wc -l' 'seq 1000000000 | grep x' \
    'while :; do echo a; done | cat > /dev/null'; do
    timeout 30 "$W" -r -c "__ctrlc 300; $command; echo not reached" 2>&1
    echo "$command: $?"
done

echo "=== a redirected stage before others"
printf 'x\ny\n' > small
for i in {1..30}; do
    r=$(tr x z < small | head -1 | cat 2> /dev/null; cat < small 2> err | tail -1 2>&1 | cat)
    [ "$r" = $'z\ny' ] || echo "lost $i: $r"
done

echo "=== a signal beside a program"
"$W" -c 'trap "echo bye" EXIT; ping -n 9 127.0.0.1 | cat > /dev/null; echo not reached' > killed &
sleep 1
kill $!
wait $!
echo "status $?, $(cat killed)"

cd /
rm -rf "$D"
