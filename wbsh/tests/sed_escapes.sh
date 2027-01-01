#!/bin/bash
# GNU sed's escapes for characters: in patterns, inside brackets, in
# replacements, in y and in the text of a, i and c.

echo "=== patterns"
printf 'a\r\n' | sed 's/\r$/R/'
printf 'a\r\n' | sed -E 's/\r+$/R/'
printf 'x\fy\vz\a\n' | sed 's/\f/1/;s/\v/2/;s/\a/3/'
printf 'A\001Z é\n' | sed 's/\d065/1/;s/\cA/2/;s/\o132/3/;s/\xc3\xa9/e/'
printf 'tab\there\n' | sed '/\t/s/\t/T/'

echo "=== a number is a character, not an operator"
printf 'a.b*c^d$\n' | sed 's/\x2e/1/;s/\x2a/2/;s/\x5e/3/;s/\x24/4/'
printf 'a+b(c)d|\n' | sed 's/\x2b/1/;s/\x28/2/;s/\x29/3/;s/\x7c/4/'
printf 'a+b(c)d|\n' | sed -E 's/\x2b/1/;s/\x28/2/;s/\x29/3/;s/\x7c/4/'

echo "=== brackets"
printf 'a\tb\n' | sed 's/[^\t]/x/g'
printf 'a\nb\n' | sed 'N;s/[^\n]/x/g'
printf 'ab 12\t\n' | sed 's/[[:space:]\t]/_/g;s/[[:digit:]\x61]/D/g'
printf 'a\\tb\n' | sed 's/[\\t]/x/g'
printf 'a.b\\w\n' | sed 's/[\.]/x/g;s/[\w]/y/g'
printf 'a\\tb]\n' | sed 's/[\]/x/;s/[]\]/y/;s/[^]a]/z/'

echo "=== replacements, y and text"
printf 'a\n' | sed 's/a/\x26\t\x41\o102\d067\cA/' | od -An -c
printf 'a\tb\n' | sed 'y/\t/T/'
printf 'x\n' | sed 'a one\ttwo'
