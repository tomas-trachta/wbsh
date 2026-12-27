# grep over more files than it opens ahead: order, names, limits, errors and
# early exits stay those of one file after another.
d=$(mktemp -d)
cd "$d"

for dir in a b/deep c; do
    mkdir -p "tree/$dir"
    for n in $(seq 100 199); do
        echo "line $dir $n" > "tree/$dir/f$n.txt"
    done
done
echo "needle here" > tree/b/deep/f150.txt
echo "needle too" > tree/c/f199.log
: > tree/a/empty
printf 'needle\0binary\n' > tree/c/data.bin

echo "== order"
grep -r line tree | sort -c -t: -k1,1 && echo "sorted"
grep -r line tree | wc -l
grep -r line tree | sed -n '1p;101p;$p'

echo "== names, counts, missing"
grep -rl needle tree
grep -rc needle tree | grep -v ':0$'
grep -rL line tree

echo "== filters"
grep -r --include='*.log' needle tree
grep -r --exclude='*.bin' --exclude-dir=deep needle tree

echo "== operands"
grep -h "1[05]0" tree/a/*.txt tree/c/*.txt
grep needle tree/c/f199.log missing tree tree/b/deep/f150.txt
echo "status $?"
grep -s needle missing tree/c/f199.log
echo "status $?"
echo "needle on stdin" | grep needle tree/c/f199.log - tree/b/deep/f150.txt

echo "== early exits"
grep -rq line tree
echo "status $?"
grep -r line tree | head -n 2
grep -rm1 -h line tree | wc -l
grep -r nothing tree
echo "status $?"

echo "== files can go at once"
grep -rq line tree
rm -r tree && echo "removed"

cd /
rm -rf "$d"
