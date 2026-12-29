#!/bin/bash
# The text commands read whole blocks, sort -n compares numbers packed into
# an integer, and tail searches a file from its end: lines on the edge of a
# block, long numbers, and a stream that starts in the middle.

seq 1 30000 > _tb_long.txt

echo "=== lines across blocks"
for command in 'nl' 'uniq' 'cut -c1-9' 'sort -n' 'cat'; do
    $command _tb_long.txt | md5sum
    cat _tb_long.txt | $command | md5sum
done

echo "=== tail finds its lines from the end"
for count in 0 1 2 11000 29999 30000 40000; do
    tail -n $count _tb_long.txt | md5sum
    cat _tb_long.txt | tail -n $count | md5sum
done
printf 'a\nb' | tail -n 1; echo '|'
printf 'a\n\n\n' | tail -n 2 | od -c
printf 'a\nb' > _tb_short.txt
tail -n 1 _tb_short.txt; echo '|'
{ read first; read second; tail -n 99999; } < _tb_long.txt | head -n 2
{ tail -n 1; echo "then [$(cat)]"; } < _tb_long.txt

echo "=== wc counts only what was asked for"
printf 'caf\303\251  two\twords\nlast' > _tb_short.txt
for option in -l -w -c -m -L -lwc -mL; do wc $option _tb_short.txt; done
wc -lwcL < _tb_long.txt

echo "=== base64 in pieces"
base64 _tb_long.txt | base64 -d | cmp - _tb_long.txt && echo same
for wrap in 0 1 7 64 100000; do base64 -w $wrap _tb_long.txt | md5sum; done
for text in '' a ab abc abcd; do printf "$text" | base64; done
yes 5 | base64 | head -n 1

echo "=== sort -n past the packed digits"
printf '%s\n' 123456789012345679 123456789012345678 12345678901234567 0.00000000000000000002 \
    0.00000000000000000001 0 -0 -0.00000000000000000001 -123456789012345679 -123456789012345678 \
    1.50 1.5 1.05 -1.05 007 7 +3 '' text > _tb_short.txt
sort -n _tb_short.txt
echo --
sort -ns _tb_short.txt | head -n 9
echo --
sort -nu _tb_short.txt | wc -l
echo --
printf 'b 10\na 9\nc 9.5\n' | sort -k2nr

echo "=== comm"
seq 1 30000 | sort > _tb_left.txt
seq 5 30004 | sort > _tb_right.txt
comm -12 _tb_left.txt _tb_right.txt | wc -l
comm -3 _tb_left.txt _tb_right.txt
printf 'a\0b\n' > _tb_short.txt
comm _tb_short.txt _tb_short.txt | od -c
comm <(yes a) <(yes a) | head -n 1

rm -f _tb_long.txt _tb_short.txt _tb_left.txt _tb_right.txt
