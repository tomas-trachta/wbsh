#!/bin/bash
# The helpers that tools' completion scripts expect from bash-completion
# (#328): _get_comp_words_by_ref, _init_completion, _filedir and
# __ltrim_colon_completions. `__lineedit` types its arguments into a fresh
# line editor and prints the line as [before cursor][after cursor].

D=$(mktemp -d) || exit 1
cd "$D" || exit 1
mkdir sub
touch a.json b.YAML c.txt 'with space.json'

show() {
	printf 'cur=<%s> prev=<%s> cword=%s words=' "$cur" "$prev" "$cword"
	printf '<%s>' "${words[@]}"
	echo "${split:+ split=$split}"
}

echo "=== _get_comp_words_by_ref"
by_ref() {
	local cur prev words cword
	_get_comp_words_by_ref "${options[@]}" cur prev words cword
	show
}
complete -F by_ref tool
options=()
__lineedit 'tool run --name=va' '<TAB>'
options=(-n =:)
__lineedit 'tool run --name=va' '<TAB>'
__lineedit 'tool run --name=' '<TAB>'
__lineedit 'tool --a=b --c = d ' '<TAB>'
__lineedit 'tool --name=value next' '<C-a>' '<M-f>' '<M-f>' '<C-f>' '<C-f>' '<TAB>'

echo "=== into variables of other names"
named() {
	local here before all index
	_get_comp_words_by_ref -c here -p before -w all -i index -n =
	echo "$here|$before|${all[*]}|$index"
}
complete -F named tool
__lineedit 'tool a --b=c' '<TAB>'

echo "=== _init_completion"
init() {
	local cur prev words cword split
	COMPREPLY=(old)
	_init_completion "${options[@]}"
	echo "status $?, ${#COMPREPLY[@]} replies: ${COMPREPLY[*]}"
	show
}
complete -F init tool
options=(-n =)
__lineedit 'tool > out 2>&1 x --y=z' '<TAB>'
options=(-s)
__lineedit 'tool --name=va' '<TAB>'
__lineedit 'tool --name va' '<TAB>'
options=()
__lineedit 'tool x > a' '<TAB>'
options=(-o json)
__lineedit 'tool x > ' '<TAB>'

echo "=== _filedir"
files() {
	local cur=$2
	_filedir "${options[@]}"
	printf '%s\n' "${COMPREPLY[@]}"
}
complete -F files tool
options=()
__lineedit 'tool ' '<TAB>' | sort
options=(-d)
__lineedit 'tool ' '<TAB>'
options=('json|yaml')
__lineedit 'tool ' '<TAB>' | sort
quiet() { local cur=$2; _filedir json; }
complete -F quiet tool
__lineedit 'tool wi' '<TAB>'

echo "=== unknown options"
_filedir --bogus; echo "status $?"
_init_completion --bogus; echo "status $?"
_get_comp_words_by_ref --bogus; echo "status $?"

echo "=== __ltrim_colon_completions"
colon() {
	local cur
	_get_comp_words_by_ref -n : cur
	COMPREPLY=($(compgen -W 'image:latest image:stable' -- "$cur"))
	__ltrim_colon_completions "$cur"
}
complete -F colon tool
__lineedit 'tool image:la' '<TAB>'
COMP_WORDBREAKS+=:
__lineedit 'tool image:la' '<TAB>'

echo "=== a generated script"
__tool_init_completion() {
	COMPREPLY=()
	_get_comp_words_by_ref "$@" cur prev words cword
}
__start_tool() {
	local cur prev words cword split
	if declare -F _init_completion > /dev/null 2>&1; then
		_init_completion -n =: || return
	else
		__tool_init_completion -n =: || return
	fi
	COMPREPLY=($(compgen -W 'checkout --repo=' -- "$cur"))
}
complete -o default -F __start_tool tool
__lineedit 'tool pr ch' '<TAB>'

echo "=== a function of one's own comes first"
_get_comp_words_by_ref() { cur=mine; }
own() { local cur; _get_comp_words_by_ref cur; echo "$cur"; }
complete -F own tool
__lineedit 'tool x' '<TAB>'

cd /
rm -rf "$D"
