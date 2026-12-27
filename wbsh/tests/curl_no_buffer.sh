# curl passes a body on as it arrives: to a pipe always, to a file with -N.
# The server sends its second line only once the first one was seen.
. helpers/httpd.sh
httpd_start

echo "== to a pipe"
curl -s "$BASE/drip" | while read -r line; do
    : > "$HTTPD_DIR/port.seen"
    echo "$line"
done

echo "== -N to a file"
rm -f "$HTTPD_DIR/port.seen"
curl -sN -o "$HTTPD_DIR/body" "$BASE/drip" &
for _ in $(seq 100); do
    [ -s "$HTTPD_DIR/body" ] && break
    sleep 0.05
done
: > "$HTTPD_DIR/port.seen"
wait $!
cat "$HTTPD_DIR/body"

echo "== compressed and cut off"
curl -s --compressed "$BASE/gzip" | cat
curl -s "$BASE/short" | cat
echo "status ${PIPESTATUS[0]}"

httpd_stop
