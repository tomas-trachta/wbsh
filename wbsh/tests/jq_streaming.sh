# jq prints each result when its input arrives, stops when nobody reads on,
# and leaves the name to an installed jq when the built-in is turned off.
exec 3< <( { echo '{"n":1}'; sleep 5; echo '{"n":2}'; } | jq --unbuffered -c .n )
SECONDS=0
read -r first <&3
echo "first $first"
(( SECONDS < 4 )) && echo "before the second was written"
read -r second <&3
echo "second $second"
exec 3<&-

yes '{"n":3}' | jq .n | head -2
jq -n 'repeat(1)' | head -2

type -t jq
enable -n jq
PATH= type -t jq || echo "off"
enable jq
jq -n 1
