#!/bin/bash
# What a subshell must leave alone in its parent, and what a pipeline stage
# must see as its parent does.

echo "=== completions"
complete -W 'a b' kept
(complete -r kept; complete -W x inner; complete -p)
complete -p
: "$(complete -r kept)"
complete -r kept | cat
complete -p
(complete -p kept)

echo "=== the name of the directory"
long=$(mktemp -d)/a-directory-with-a-long-name
mkdir "$long"
short=$(cygpath -d "$long" | tr '\\' '/')
cd "$short" || exit 1
here=$PWD
same() { [ "$1" = "$here" ] && echo same || echo "different: $1"; }
echo x | { read -r _; same "$PWD"; }
echo x | (same "$PWD")
{ sleep 0; same "$PWD"; } | cat
mkdir sub
echo x | { cd sub; cd ..; same "$PWD"; }

echo "=== a PWD that names another place is not believed"
PWD=/nowhere/at/all "$BASH" -c '[ "$PWD" = /nowhere/at/all ] && echo believed || echo refused'
