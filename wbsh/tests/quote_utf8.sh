# Text outside ASCII stays readable when it is quoted for reuse.

name='kůň.txt'
spaced='žluť 日本 🐎'

printf '%q\n' "$name" "$spaced"
echo "${name@Q} ${spaced@Q}"
declare -p name spaced

echo "=== with a control character or a stray byte"
mixed=$'kůň\tž'
stray=$'ů\257'
printf '%q\n' "$mixed" "$stray"
eval "again=$(printf '%q' "$stray")"
[[ $again == "$stray" ]] && echo same
