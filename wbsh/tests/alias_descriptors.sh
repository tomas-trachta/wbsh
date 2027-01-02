#!/bin/bash
# Probe: aliases named like file descriptors, which oh-my-bash defines.

shopt -s expand_aliases
alias 0='echo ZERO' 1='echo ONE' 2='echo TWO' 7='echo SEVEN' {fd}='echo BRACED'

echo "=== 1. the number of a redirection is not an alias"
(echo err >&2; echo out) 2> /dev/null
(echo both >&2) 2>&1
2> /dev/null echo leading
2>&1 echo duplicated
0< /dev/null cat; echo "cat rc=$?"
while read -r line; do echo "$line"; done 0<<< here

echo "=== 2. a number that is a command still is"
2
7 x
2 > /dev/null; echo "spaced rc=$?"

echo "=== 3. nor after or inside another alias"
alias run='echo ' target=TARGET quiet='2>/dev/null cat'
run 2>/dev/null target
run 2 target
echo piped | quiet
quiet /nonexistent; echo "quiet rc=$?"

echo "=== 4. a {name} in front of a redirection can be one"
{fd}> /dev/null echo named

echo "=== 5. in compound commands and substitutions"
if true; then 2>/dev/null echo then; fi
for i in 1; do (echo loop) 1>&2; done 2>&1
{ echo brace; } 2>/dev/null
echo "$( (echo err >&2; echo sub) 2>/dev/null )"
