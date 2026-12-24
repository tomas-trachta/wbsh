#!/bin/bash
# `$(...)`, here-documents and here-strings where no temp file can be
# created, as in an AppContainer whose %TEMP% is out of reach (#306).

W=$BASH
MISSING='C:\wbsh-no-such-dir\temp'

without_temp() {
    TEMP=$MISSING TMP=$MISSING "$W" -r -c "$1"
}

without_temp '
    IFS=$'"'\n'"'
    x=$(printf "one.txt\n")
    a=($(printf "one.txt\ntwo.txt\n"))
    printf "scalar=<%s> array=%s\n" "$x" "${#a[@]}"
'

without_temp '
    echo "external=<$(cmd.exe //c echo hello)>"
    echo "nested=<$(echo "a$(echo "b$(echo c)")")>"
    echo "pipeline=<$(printf "b\na\n" | sort | head -1)>"
    echo "current=<${ echo here; }>"
    echo "empty=<$(true)>"
    x=$(echo out; exit 3); echo "status=$? <$x>"
    x=$(exit 4); echo "status=$? <$x>"
'

without_temp '
    big=$(seq 1 100000)
    echo "big=${#big} last=${big##*$'"'\n'"'}"
    for i in {1..300}; do x=$(echo $i); [ "$x" = "$i" ] || echo "lost $i"; done
    echo "loop done"
'

without_temp '
    start=$SECONDS
    x=$(sleep 12 2>&1 & echo started)
    [ $((SECONDS - start)) -lt 10 ] && echo "background=<$x>"
'

without_temp '
    cat <<END
here $((1 + 1))
END
    cat <<< "string"
    read -r first <<< "one two"; echo "read=<$first>"
    text=$(seq 1 50000)
    wc -l <<< "$text" | tr -d " "
    head -1 <<< "$text"
    echo "both=<$(cat <<< inner)>"
'
