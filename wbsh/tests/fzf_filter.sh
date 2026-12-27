#!/bin/bash
# The options of the built-in fzf: `--filter` answers as the real one does,
# the rest is typed through `__fzf`, which takes options from
# $FZF_DEFAULT_OPTS.

T=_fzf_filter_tmp
rm -rf $T
mkdir -p $T
unset FZF_DEFAULT_OPTS
PATH=

list() {
	printf '%s\n' 'src/main.cpp' 'src/fooBar.h' 'src/foo_bar.cpp' 'docs/Foo Bar.md' \
		'tests/foobar.sh' 'README.md' 'kůň.txt' 'a  long line about a foo and a bar'
}

show() {
	echo "--- $*"
	list | fzf "$@"
	echo "rc=$?"
}

echo "=== fuzzy, best first"
show --filter foobar
show -f fb
show --filter kun
show --filter ků
show -f ''
show --filter nothing-like-it
echo "=== the query's syntax"
show -f 'foo bar'
show -f "'bar"
show -f '^src .cpp$'
show -f 'foo !src'
show -f '!foo'
show -f 'main | readme'
show -f 'foo\ bar'
show -e -f 'fb'
show +x -f '^src'
echo "=== case"
show -f Foo
show -i -f Foo
show +i -f foo
echo "=== order"
show --no-sort -f foo
show +s --tac -f foo
show --tiebreak=begin -f foo
show --tiebreak=index -f foo
show --scheme=path -f bar
echo "=== reading and printing"
printf 'one\ntwo\0three\0' | fzf --read0 --print0 -f o | tr '\0\n' '@/'; echo
printf '\033[31mred\033[0m apple\n' | fzf --ansi -f 'red apple'
printf 'dos\r\nline\r\n' | fzf -f dos | od -c
show --print-query -f main
show --header-lines=2 -f src
echo "=== nobody has to be asked"
show -q readme -1
show --query=zzz --exit-0
echo "=== what is not known is an error, what only looks different is not"
show --filter main --bind 'enter:accept'
show --filter main --border --color=dark --preview 'cat {}' --layout=reverse
show --filter main --height=x
show --filter main stray
echo "=== FZF_DEFAULT_OPTS"
export FZF_DEFAULT_OPTS="--exact --bind 'enter:accept' --border --no-such=1 --height 40%"
show -f fb
show --no-exact -f fb
echo "=== several picks"
export FZF_DEFAULT_OPTS=--multi
seq 5 | __fzf '<TAB>' '<DOWN>' '<TAB>' '<ENTER>'
seq 5 | __fzf '<DOWN>' '<DOWN>' '<TAB>' '<BTAB>' '<BTAB>' '<ENTER>'
seq 5 | __fzf '<TAB>' '<UP>' '<TAB>' '<DOWN>' '<ENTER>'
seq 5 | FZF_DEFAULT_OPTS='-m2' __fzf '<TAB>' '<TAB>' '<TAB>' '<ENTER>'
seq 3 | FZF_DEFAULT_OPTS='-m --cycle' __fzf '<UP>' '<TAB>' '<ENTER>'
echo "=== prompt, header, query and marks on the screen"
seq 30 | FZF_DEFAULT_OPTS='-m --prompt "pick: " --header "head line" --header-lines=1 -q 1' \
	__fzf -o -r 3 '<TAB>' '<ENTER>' | tail -n 7
echo "=== answers about itself"
fzf --version
fzf --help | head -n 1
eval "$(fzf --bash)"
declare -F | grep fzf

rm -rf $T
