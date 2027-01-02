show() {
    echo "$1: [${FUNCNAME[*]}] n=${#FUNCNAME[@]} lines=[${BASH_LINENO[*]}] files=${#BASH_SOURCE[@]}"
}

inner() { show inner; }
outer() { inner; show outer; inner; }

echo "start: n=${#FUNCNAME[@]} set=${FUNCNAME+yes} lines=[${BASH_LINENO[*]}] files=${#BASH_SOURCE[@]}"
outer
echo "after: n=${#FUNCNAME[@]} set=${FUNCNAME+yes} lines=[${BASH_LINENO[*]}] files=${#BASH_SOURCE[@]}"
outer
echo "again: n=${#FUNCNAME[@]} set=${FUNCNAME+yes}"
declare -p FUNCNAME

part=$(mktemp)
cat > "$part" <<'PART'
echo "sourced: n=${#FUNCNAME[@]} set=${FUNCNAME+yes} lines=[${BASH_LINENO[*]}] files=${#BASH_SOURCE[@]}"
outer
echo "sourced again: n=${#FUNCNAME[@]} files=${#BASH_SOURCE[@]}"
PART

. "$part"
echo "after source: n=${#FUNCNAME[@]} files=${#BASH_SOURCE[@]}"

loads() { . "$part"; show loads; }
loads
echo "after loads: n=${#FUNCNAME[@]} files=${#BASH_SOURCE[@]}"
rm -f "$part"

countdown() {
    (($1 == 0)) && { show bottom; return; }
    countdown $(($1 - 1))
}
countdown 3

FUNCNAME=changed
echo "assigned: n=${#FUNCNAME[@]}"
inner

BASH_LINENO=(7 7)
inner
echo "overwritten: lines=[${BASH_LINENO[*]}]"

(inner; echo "subshell: n=${#FUNCNAME[@]}")
echo "captured: $(inner)"

trap 'echo "debug in ${FUNCNAME[0]:-none}"' DEBUG
inner
trap - DEBUG
