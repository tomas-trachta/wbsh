#!/bin/bash
# `$(...)` drops trailing newlines, `\r\n` ones included, and keeps a CR
# that no newline follows, as Git Bash does (#291).

show() {
    printf '%-16s%s\n' "$1" "$(printf '%s' "$2" | od -An -c | tr -s ' ')"
}

echo "=== a CR without a newline is kept"
for text in '\r' 'a\r' 'a\r\r' 'a\r\n\r' 'a\n\r'; do
    show "$text" "$(printf "$text")"
done

echo "=== trailing newlines go, CRLF ones too"
for text in '\n' '\r\n' 'a\n\n' 'a\r\n' 'a\r\n\r\n' 'a\r\n\n' 'a\n\r\n'; do
    show "$text" "$(printf "$text")"
done

echo "=== only one CR belongs to a newline"
for text in 'a\r\r\n' 'a\r\r\n\r\n' 'a\r\nb\r\n'; do
    show "$text" "$(printf "$text")"
done

echo "=== every form of substitution"
mkdir -p _run_tmp
printf 'a\r' > _run_tmp/trailing_cr
show 'backquotes' "`printf 'a\r'`"
show 'file' "$(< _run_tmp/trailing_cr)"
show 'current shell' "${ printf 'a\r'; }"
show 'native program' "$(cmd.exe //c echo a)"
rm -f _run_tmp/trailing_cr
