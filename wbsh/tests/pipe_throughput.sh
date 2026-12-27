#!/bin/bash
# Pipes hold 64 KB, as on Linux: a writer of less than that ends before
# anything is read, and nothing is lost in longer pipelines.

echo "=== a writer does not wait for its reader"
D=$(mktemp -d) || exit 1
{ head -c 60000 /dev/zero; echo done > "$D/written"; } | {
	for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
		[ -f "$D/written" ] && break
		sleep 0.25
	done
	[ -f "$D/written" ] && echo "written before the first read"
	wc -c
}

echo "=== all bytes arrive"
head -c 3000000 /dev/zero | cat | cat | cat | wc -c
seq 200000 | cat | cat | cksum
seq 200000 | cksum

echo "=== coproc"
coproc cat
out=${COPROC[1]}
seq 1000 >&$out
eval "exec $out>&-"
wc -l <&"${COPROC[0]}"

rm -rf "$D"
