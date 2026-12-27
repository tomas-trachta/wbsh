#!/bin/bash
# `help`: every shell builtin and keyword has a text, patterns and the
# options -s and -d, and carried commands point to their manual page.

echo "=== a builtin"
help shift
echo "=== a keyword"
help for
echo "=== a carried command"
help cat
echo "=== several, and one there is not"
help true nosuchtopic false; echo "status $?"
echo "=== patterns"
help -d 'un*'
help -d '[['
help -d '('
help -d get
echo "=== only the synopsis"
help -s fc if
echo "=== every shell builtin and keyword has a text"
for name in $(compgen -b) '!' '(' '((' '[[' case coproc for function if select time until while '{'; do
    case $(help -d -- "$name") in
        "$name - "?*) ;;
        *) continue ;;
    esac
    help -- "$name" | grep -q '^    See `man\|^$' || echo "no text: $name"
done
echo "=== no line of a text is wider than a small window"
for name in $(compgen -b); do help -- "$name"; done | grep '^ ' | awk 'length($0) > 78'
echo "=== the index"
help | grep -c '__'
help | grep -o '\bcoproc\b\|\bzip\b\|\bcd\b'
echo "=== the manual page has the text too"
MANWIDTH=80 man shift | sed -n '/^DESCRIPTION/,/^SEE/p'
echo "=== bad usage"
help -z; echo "status $?"
