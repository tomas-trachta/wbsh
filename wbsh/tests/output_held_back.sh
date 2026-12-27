# Filters that pass each line on while their input is still open. The writer
# sends its second line only after the reader has seen the first one, so a
# filter that holds output back runs into the timeout instead.
d=$(mktemp -d)
cd "$d"

passes_on() {
    local name=$1
    shift
    rm -f seen
    {
        echo "a first"
        for _ in $(seq 100); do
            [ -e seen ] && break
            sleep 0.05
        done
        [ -e seen ] && echo "a second" || echo "a late"
    } | "$@" | while read -r line; do
        : > seen
        echo "$name: $line"
    done
}

echo "== line by line"
passes_on tee tee log
cat log
passes_on "grep --line-buffered" grep --line-buffered a
passes_on "sed -u" sed -u 's/a/the/'
passes_on "sed --unbuffered -n" sed --unbuffered -n '/a/p'

echo "== the log grows as well"
rm -f log seen
{
    echo one
    for _ in $(seq 100); do
        [ -s log ] && break
        sleep 0.05
    done
    [ -s log ] && echo "log was written" || echo "log was empty"
} | tee log

echo "== tee options"
echo more | tee --append log > /dev/null
echo again | tee -ai log > /dev/null
cat log
echo x | tee missing/file kept
echo "status ${PIPESTATUS[1]}"
cat kept
echo x | tee --bogus
echo "status ${PIPESTATUS[1]}"
echo x | tee --output-error=never
echo "status ${PIPESTATUS[1]}"
seq 100000 | tee -p all | head -n 1
wc -l < all
seq 5 | tee copy1 copy2 | wc -l
cmp copy1 copy2 && echo "copies are equal"

cd /
rm -rf "$d"
